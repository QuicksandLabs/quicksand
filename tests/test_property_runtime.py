import json
import re

from support import CompilerCase


class PropertyRuntime(CompilerCase):
    def test_each_trial_restores_zero_and_explicit_atomic_initializers(self):
        self.source("""atomic int value = 5
atomic int other
test "reset" {
    property int n
    assert value.load() == 5
    assert other.load() == 0
    value.store(n)
    other.store(11)
}
test "next" {
    property bool b
    assert value.load() == 5
    assert other.load() == 0
    if b { other.store(12) }
}
""")
        for mode in ("test", "cover", "fuzz"):
            with self.subTest(mode=mode):
                self.command(mode, "--cases=35")

    def test_atomic_state_reset_during_shrink_and_replay(self):
        self.source("""atomic int value = 5
test "state" {
    property int n where 1 <= n <= 200
    assert value.load() == 5
    value.store(n)
    note f"selected {n}"
    assert value.load() < 99
}
""")
        failed = self.command("test", "--seed=123", status=1)
        match = re.search(rb"--replay ([0-9a-f]{64})", failed.stderr)
        self.assertIsNotNone(match, failed.stderr)
        self.assertIn(b"selected 99", failed.stderr)
        replay = self.command("test", "--replay", match[1].decode(), status=1)
        self.assertIn(b"exact replay", replay.stderr)
        self.assertIn(b"selected 99", replay.stderr)

    def test_event_names_only_accept_displayable_unicode(self):
        for label, detail in [(r"\xff", "UTF-8"), (r"\n", "control byte"), (r"\x00", "control byte")]:
            self.reject('test "event" { event "' + label + '" }\nprint(1)', detail)
        self.source('test "event" { event "Ω😀" }')
        result = self.command("test")
        self.assertIn("event Ω😀: 1", result.stdout.decode())

    def test_same_event_label_aggregates_across_branches_and_generators(self):
        self.source("""property_generator bool flag() {
    property bool b
    event "seen"
    return b
}
test "events" {
    property b = flag()
    if b { event "seen" } else { event "seen" }
}
""")
        result = self.command("test", "--cases=38")
        self.assertEqual(result.stdout.count(b"event seen"), 1)
        self.assertIn(b"event seen: 76", result.stdout)
        self.command("cover", "--cases=38")
        events = self.command("query", "--format=json", "select hits from coverage where kind='event'")
        rows = json.loads(events.stdout)
        self.assertEqual(len(rows), 3)
        self.assertEqual(sum(item["hits"] for item in rows), 76)

    def test_automatic_generator_ambiguity_is_rejected(self):
        self.reject("""property_generator int { return 4 }
property_generator int { return 5 }
test "ambiguous" { property int x; assert x==4 }
print(1)
""", "duplicate declaration")

    def test_worker_cannot_own_generator_tape(self):
        self.source("""property_generator int draw() { property int i; return i }
test "bad" (sched=Scheduler()) {
    x = spawn draw()
    i = await x
    assert i == 5
}
""")
        self.assertIn(b"property generator", self.command("test", status=1).stderr)

    def test_scheduler_is_fresh_and_workers_are_measured_each_trial(self):
        self.source("""twice(int x) { sim.track(x); return x*2 }
test "work" (sched=Scheduler(threads=2)) {
    property int i where 0 <= i <= 8
    x = spawn twice(i)
    y = await x
    assert y == i*2
    event "completed"
}
""")
        for mode in ("cover", "fuzz"):
            with self.subTest(mode=mode):
                result = self.command(mode, "--cases=24", "--format=json")
                data = json.loads(result.stdout)
                self.assertEqual(data["cases"], 24)
                self.assertEqual(data["measurements"][0]["hits"], 24)
                self.assertIn(b"event completed: 24", result.stderr)

    def test_os_thread_has_the_right_case_scope(self):
        self.source("""worker(int x) { sim.track(x); return x+1 }
test "joined" {
    property int n where 0 < n < 20
    t = thread.start(worker, n)
    i = join(t)
    assert i == n+1
    event "worker joined"
}
""")
        data = json.loads(self.command("cover", "--cases=16", "--format=json").stdout)
        self.assertEqual(data["measurements"][0]["hits"], 16)

    def test_secondary_and_additional_failures_survive_confirmation_and_replay(self):
        self.source("""linear(commit, fail=rollback) struct Transaction { int id }
commit(Transaction t) { _ = destruct t }
rollback(Transaction t) { _ = destruct t; panic("secondary") }
test "cleanup" {
    property int n
    a = Transaction(n)
    b = Transaction(n)
    panic("primary")
}
""")
        initial = self.command("test", status=1)
        token = re.search(rb"--replay ([a-f0-9]{64})", initial.stderr)[1].decode()
        replay = self.command("test", "--replay", token, status=1)
        self.assertIn(b"exact replay", replay.stderr)
        for result in (initial, replay):
            self.assertIn(b"panic at line 8: primary\nsecondary panic at line 3: secondary\n", result.stderr)
            self.assertIn(b"additional cleanup failures", result.stderr)

    def test_parent_failure_drains_tasks_and_preserves_both_causes(self):
        self.source("""child() { panic("secondary") }
test "cleanup" (sched=Scheduler(threads=2)) {
    property int n
    spawn child()
    panic("primary")
}
""")
        result = self.command("test", status=1)
        self.assertIn(b"panic at line 5: primary\nsecondary panic at line 1: secondary", result.stderr)
        self.assertIn(b"external effects", result.stderr)
        self.assertNotIn(b"--replay", result.stderr)

    def test_failure_before_saved_choice_is_not_silently_discarded(self):
        base = """test "order" {
    property int x
    property int y
    assert false
}
"""
        self.source(base)
        initial = self.command("test", status=1)
        token = re.search(rb"--replay ([a-f0-9]{64})", initial.stderr)[1].decode()
        self.source(base.replace("property int y", 'if x==0 { panic("new") }\n    property int y'))
        for args in [(), ("--replay", token)]:
            result = self.command("test", *args, status=1)
            self.assertIn(b"execution diverged at choice 2", result.stderr)
            self.assertIn(b"panic at line 3: new", result.stderr)
            self.assertNotIn(b"exact replay", result.stderr)

    def test_choice_limit_at_sequence_boundary(self):
        source = """test "maximum" {
    property list(bool) xs where xs.len() == 65535
    assert xs.len() == 65535
}
"""
        self.source(source)
        self.command("test", "--cases=1")
        self.source(source.replace("assert xs", "property int last; assert xs"))
        result = self.command("test", "--cases=1", status=1)
        self.assertIn(b"choice or diagnostic limit exceeded", result.stderr)
        self.assertIn(b"for 'last'", result.stderr)
        self.assertNotIn(b"--replay", result.stderr)

    def test_note_budget_is_bounded_even_when_no_failure_would_be_printed(self):
        self.source("""test "notes" {
    property bool b
    for i in 0..8193 { note "payload" }
}
""")
        result = self.command("test", "--cases=1", status=1)
        self.assertIn(b"choice or diagnostic limit exceeded", result.stderr)
        self.assertNotIn(b"payload", result.stderr)

    def test_large_failure_message_is_truncated_and_identified(self):
        self.source('test "message" { property int x; panic("' + "z" * 9000 + '") }')
        result = self.command("test", "--cases=1", status=1)
        self.assertIn(b" (truncated)", result.stderr)
        self.assertNotIn(b"z" * 4097, result.stderr)
