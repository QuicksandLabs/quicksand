import json
import re
import subprocess

from support import CompilerCase


class Simulations(CompilerCase):
    def simulation(self, *args, status=0):
        result = self.command("sim", "--format=json", *args, status=status)
        report = json.loads(result.stdout)
        self.assertEqual(report["suite"], "sim")
        return report, result

    def test_named_anonymous_and_ordinary_test_are_independent(self):
        self.source("""sim "named" (runs=3, seed=0x7a3f) { event "main" }
sim (seed=18) { event "anon" }
test "ordinary" (sched=Sim(threads=4)) { event "test" }
""")
        data = self.command("sim")
        self.assertIn(b"PASS named (3 cases", data.stdout)
        self.assertIn(b"seed 31295)", data.stdout)
        self.assertIn(b"PASS sim@2:1", data.stdout)
        self.assertIn(b"event anon: 1", data.stdout)
        self.assertNotIn(b"ordinary", data.stdout)
        check = self.command("test", "--cases=4")
        self.assertIn(b"event test: 4", check.stdout)
        self.assertNotIn(b"event anon", check.stdout)
        self.assertNotIn(b"PASS named", check.stdout)
        rows = json.loads(self.command("query", "--format=json", "select name, kind from tests").stdout)
        self.assertEqual({r["name"] for r in rows if r["kind"] == "sim"}, {"named", "sim@2:1"})

    def test_tuple_overrides_one_source_setting_at_a_time(self):
        self.source("""sim "overrides" (runs=4, seed=1, sched=Sim(threads=4), search=guided) {
    property bool flag
    if flag { event "true" }
}
""")
        data = self.command("sim", "(seed=0x7a3f, search=random)")
        self.assertIn(b"4 cases", data.stdout)
        self.assertIn(b"seed 31295", data.stdout)
        self.assertIn(b"random search", data.stdout)
        other = self.command("sim", "(runs=20,sched=Sim(threads=2,interleave=atomics))")
        self.assertIn(b"20 cases", other.stdout)
        self.assertIn(b"guided search", other.stdout)
        self.assertIn(b"seed 1", other.stdout)
        self.assertEqual(data.stdout, self.command("sim", "(seed=31295,search=random)").stdout)

    def test_virtual_time_and_duration_units(self):
        self.source("""wait_a_bit() {
    start = clock.monotonic()
    sleep(5ms)
    sleep(8us)
    return clock.monotonic() - start
}
sim "time" (runs=8,clock=FakeClock()) {
    assert clock.now() == 0ns
    assert wait_a_bit() == 5008000ns
    assert clock.now() == 5008us
    sleep(10min)
    assert clock.now() == 600s + 5008us
    assert clock.monotonic() == clock.now()
    sleep(2h)
    sleep(1d)
    assert clock.now() == 26h + 10min + 5008us
}
""")
        data, _ = self.simulation("--seed=1")
        self.assertEqual(data["cases"], 8)

    def test_virtual_clock_in_regular_test(self):
        self.source("""test "simulated" (clock=FakeClock(),sched=Sim(threads=2)) {
    sleep(2min)
    assert clock.now() == 120s
}
""")
        self.command("test", "--cases=5")
        self.command("cover", "--cases=5")

    def test_time_overflow_and_negative_sleep_fail_instead_of_wrapping(self):
        self.source("""sim "overflow" {
    sleep(9223372036854775807ns)
    sleep(1ns)
}
sim "negative" { sleep(-5ms) }
""")
        for name in ("overflow", "negative"):
            with self.subTest(name=name):
                failed = self.command("sim", name, "--no-cache", status=1)
                self.assertIn(b"Overflow", failed.stderr)
        self.reject("print(9223372036854775808ns)", "literal does not fit int64")

    def test_real_time_slot_monotonic_and_duration_arithmetic(self):
        self.output("""start = clock.monotonic()
sleep(1ms)
print(clock.monotonic() - start >= 1000000ns)
print(clock.now() > 0)
print(2s - 2ms + 2us - 2ns)
""", "true\ntrue\n1998001998ns\n")

    def test_chaos_branch_and_string_eliminated_in_ordinary_binary(self):
        self.source("""faulty() {
    if chaos("special fault", 1) { panic("fault handler marker") }
    return 31
}
print(faulty())
""")
        self.command("build", "--no-cache")
        data = (self.work / "main").read_bytes()
        self.assertNotIn(b"special fault", data)
        self.assertNotIn(b"fault handler marker", data)
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=3), b"31\n")

    def test_seeded_random_faults_and_state_independent_of_parallel_compilation(self):
        self.source("""faulty() {
    if chaos("flaky", 0.5) { return true }
    return false
}
sample() { return rand() }
sim "draws" (runs=80, faults=chaos) {
    assert !chaos("never",0)
    assert chaos("always",1)
    if faulty() { event "fault" }
    if sample() < 0 { event "negative" }
}
""")
        first = self.command("sim", "--seed=32", "-j1")
        again = self.command("sim", "--seed=32", "-j2")
        other = self.command("sim", "--seed=42", "-j2")
        self.assertEqual(first.stdout, again.stdout)
        counts = re.findall(rb"event (\w+): (\d+)", first.stdout)
        self.assertEqual({name for name, _ in counts}, {b"fault", b"negative"})
        self.assertTrue(all(0 < int(count) < 80 for _, count in counts))
        self.assertNotEqual(counts, re.findall(rb"event (\w+): (\d+)", other.stdout))

    def test_guided_failure_and_replay(self):
        self.source("""faulty(int value) {
    return chaos("disk failure", 0.5) && value >= 80
}
sim "loss" (search=guided, runs=100, seed=301) {
    property int n where 0 <= n <= 100
    note f"n={n}"
    assert !faulty(n)
}
""")
        result = self.command("sim", "--report", status=1)
        self.assertIn(b"n=80", result.stderr)
        token = re.search(rb"--replay ([0-9a-f]{64})", result.stderr)
        self.assertIsNotNone(token, result.stderr)
        again = self.command("sim", "--replay", token[1].decode(), status=1)
        self.assertIn(b"exact replay", again.stderr)
        self.assertIn(b"n=80", again.stderr)

    def test_uncontrolled_input_is_rejected(self):
        self.source('sim "invalid" { line=read_line(stdin); assert line.len()>0 }')
        result = self.command("sim", status=1)
        self.assertIn(b"no model for effect 'io.read'", result.stderr)

    def test_pins_resolve_properties_only_when_synthetic_choices_share_names(self):
        self.source("""sim "n" {
    assert chaos("n",1)
    property int n
    pin n=9
    sometimes(n==9)
}
""")
        result = self.command("sim", "--check-determinism", "--seed=12")
        self.assertIn(b"1 pinned", result.stdout)

    def test_sim_settings_diagnostics_in_source_and_command_line(self):
        for settings in (
            "seed=-1", "seed=1,seed=2", "seed=18446744073709551616", "runs=0", "runs=10000001",
            "clock=Real()", "sched=Sim(threads=0)", "sched=Sim(threads=8193)", "sched=Sim(threads=1,threads=2)",
            "sched=Sim(wrong=7)", "sched=Sim(interleave=unknown)", "faults=fake", "budget=0s", "budget=1m",
            "search=neither", "runs=1,runs=2", "bad=1", "sched=Sim(),sched=Sim()", "clock=FakeClock(1)",
        ):
            with self.subTest(settings=settings):
                self.source(f'sim "bad" ({settings}) {{ assert true }}')
                self.command("sim", status=1)
                self.source('sim "good" { assert true }')
                self.command("sim", f"({settings})", status=1)

    def test_fault_and_clock_argument_validation(self):
        for body in (
            'assert chaos("name", 2)', 'assert chaos("name", -0.5)', 'assert chaos("", 0.2)',
            'assert chaos("name",1ms)',
            'assert chaos(1,0.2)', 'assert chaos("name")', 'sleep()', 'sleep(1,2)',
            'x=clock.fake()', 'x=clock.now(1)', 'sleep("5min")',
        ):
            with self.subTest(body=body):
                self.source('sim "invalid" { ' + body + " }")
                self.command("sim", status=1)
