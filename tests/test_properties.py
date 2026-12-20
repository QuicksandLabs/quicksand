import json
import re

from support import CompilerCase


RANGE = """clamp(int x, int low, int high) { return low if x < low else high if x > high else x }
test "fixed" { assert 1 == 1 }
test "choices" (cases=5, time=5s, size=200) {
    property int low where 10 <= low <= 100
    property int high where low <= high
    property x
    pin x=5, low=11, high=12
    y = clamp(x, low, high)
    assert low <= y <= high
    event "clamped"
}
"""


class Properties(CompilerCase):
    def test_inference_bounds_pin_and_fixed_case(self):
        self.source(RANGE)
        expected = self.command("test").stdout
        self.assertTrue(expected.startswith(b"PASS fixed\nPASS choices (5 cases, 1 pinned, 0 discarded"))
        self.assertIn(b"event clamped: 6\n", expected)
        self.assertEqual(expected, self.command("test", "-j", "2").stdout)
        self.assertEqual(expected, self.command("test", "--no-cache").stdout)
        self.command("fmt")
        self.assertEqual(expected, self.command("test").stdout)
        self.command("fmt", "--check")

    def test_plain_build_has_no_test_runner(self):
        self.source(RANGE + 'print("main")\n')
        self.assertEqual(self.command("run").stdout, b"main\n")
        first = self.command("build", "--asm")
        self.assertNotIn(b"rt_trial", first.stdout)
        self.assertNotIn(b"clamped", (self.work / "main").read_bytes())
        self.command("check")
        self.command("check", "--no-cache")

    def test_selector_and_seed_do_not_change_the_cached_suite(self):
        self.source(RANGE)
        whole = self.command("test").stdout
        selected = self.command("test", "--test", "choices", "--cases=2", "--seed=0x13").stdout
        self.assertNotIn(b"fixed", selected)
        self.assertIn(b"2 cases, 1 pinned", selected)
        self.assertIn(b"seed 19)", selected)
        self.assertIn(b"clamped: 3", selected)
        self.assertEqual(whole, self.command("test").stdout)
        self.assertIn(b"no matching test", self.command("test", "--test", "missing", status=1).stderr)
        self.source('test "plain" { assert true }\ntest "other" { assert true }\n')
        whole = self.command("test").stdout
        self.assertEqual(self.command("test", "--test=other").stdout, b"PASS other\n")
        self.assertEqual(whole, self.command("test").stdout)

    def test_ordinary_test_run_is_a_single_case(self):
        self.source('test "fixed" (cases=100) { event "once"; note "quiet" }\n')
        result = self.command("test", "--cases", "400")
        self.assertEqual(result.stdout, b"PASS fixed\n  event once: 1\n")
        self.assertEqual(result.stderr, b"")

    def test_formatter_preserves_grouped_property_statements_and_adjacent_calls(self):
        self.source("""assume(bool ok) { assert ok }
note(str label) { print(label) }
property(int n) { print(n) }
test "grouped spacing" (cases=4) {
    property  (bool,int) tuple
    assume   (tuple.0)
    note (f"only shown on failure: {tuple.1}")
    note("call")
    property(7)
    assume(true)
    event "accepted"
}
""")
        before = self.command("test", "--seed", "11", "--no-cache", "-j1")
        self.assertIn(b"event accepted: 4", before.stdout)
        self.command("fmt", "--check", status=1)
        self.command("fmt")
        self.command("fmt", "--check")
        formatted = self.path.read_text()
        for spelling in ("property (bool, int)", "assume (tuple.0)", 'note (f"only', 'note("call")',
                         "property(7)", "assume(true)"):
            self.assertIn(spelling, formatted)
        after = self.command("test", "--seed", "11", "-j4")
        self.assertEqual((after.stdout, after.stderr), (before.stdout, before.stderr))
        warm = self.command("test", "--seed", "11", "-j4")
        self.assertEqual((warm.stdout, warm.stderr), (after.stdout, after.stderr))

    def test_formatter_keeps_grouped_notes_on_failing_tests(self):
        self.source("""test "failed note" {
    note  ("final note")
    note /* preserve */ ("with comment")
    assert false
}
""")
        before = self.command("test", "--seed", "11", "--no-cache", status=1)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertIn('note ("final note")', self.path.read_text())
        self.assertIn('note /* preserve */ ("with comment")', self.path.read_text())
        after = self.command("test", "--seed", "11", "--no-cache", status=1)
        self.assertEqual(after.stdout, before.stdout)
        for result in (before, after):
            self.assertIn(b"final note\n", result.stderr)
            self.assertIn(b"with comment\n", result.stderr)
            self.assertIn(b"failed note", result.stdout)

    def test_failed_addition_shows_a_minimal_overflow_and_continues(self):
        self.source("""test "add" {
    property int a
    property int b
    note f"add {a} and {b}"
    assert a + b == b + a
}
test "still runs" { assert true }
""")
        result = self.command("test", "--seed", "11", "--no-cache", status=1)
        self.assertIn(b"FAIL add", result.stdout)
        self.assertIn(b"PASS still runs", result.stdout)
        self.assertIn(b"IntegerOverflow", result.stderr)
        self.assertIn(b"seed 11", result.stderr)
        self.assertEqual(result.stderr.count(b"add "), 2)
        a, b = map(int, re.search(rb"add (-?\d+) and (-?\d+)", result.stderr).groups())
        self.assertIn(a + b, [-2147483649, 2147483648])

    def test_shrinks_only_matching_failure_and_displays_only_final_note(self):
        self.source("""test "threshold" {
    property int n where 10 <= n <= 200
    note f"selected {n}"
    assert n < 101
}
""")
        result = self.command("test", "--no-cache", status=1)
        self.assertIn(b"n = 101", result.stderr)
        self.assertIn(b"selected 101\n", result.stderr)
        self.assertEqual(result.stderr.count(b"selected "), 1)
        self.assertRegex(result.stderr, rb"shrunk [1-9]\d* times")
        self.assertNotIn(b"--replay", result.stderr)

    def test_dependent_draws_and_sampling_inside_a_loop(self):
        self.source("""test "sequence" (cases=75) {
    for step in 0..9 {
        property op = one_of("push","pop")
        if op == "push" {
            property int x where step <= x <= 50
            assert step <= x <= 50
            event "push"
        } else { event "pop" }
    }
}
""")
        result = self.command("test")
        counts = list(map(int, re.findall(rb"event \w+: (\d+)", result.stdout)))
        self.assertEqual(sum(counts), 750)
        self.assertEqual(len(counts), 2)
        self.assertTrue(all(counts))

    def test_discarded_cases_do_not_contribute_coverage_or_events(self):
        self.source("""test "discard" (cases=5) {
    property bool flag
    event "before"
    sometimes(!flag)
    sim.track(flag)
    assume flag
    event "after"
}
""")
        result = self.command("test", status=1)
        self.assertIn(b"missing required coverage", result.stderr)
        self.assertIn(b"before: 5", result.stdout)
        self.assertIn(b"after: 5", result.stdout)
        report = json.loads(self.command("cover", "--format=json", status=1).stdout)
        self.assertEqual(report["tests"], 1)
        self.assertEqual(report["cases"], 5)
        self.assertEqual([r["hits"] for r in report["coverage"] if r["required"]], [0])
        self.assertEqual(report["measurements"][0]["hits"], 5)

    def test_project_queries_identify_properties_and_exact_witnesses(self):
        self.source(RANGE)
        report = json.loads(self.command("cover", "--format=json").stdout)
        self.assertEqual((report["tests"], report["cases"], report["skipped"]), (2, 7, 0))
        tests = self.command("query", "--format=json", "select name,kind from tests order by name")
        self.assertEqual(json.loads(tests.stdout), [{"name": "choices", "kind": "property"},
                                                   {"name": "fixed", "kind": "test"}])
        sql = "select hits,outcome,witnesses from coverage where kind='event'"
        rows = json.loads(self.command("query", "--format=json", sql).stdout)
        self.assertEqual([(r["hits"], r["outcome"]) for r in rows], [(6, "clamped")])
        self.assertEqual(len(rows[0]["witnesses"]), 1)
        self.assertIn("seed=", rows[0]["witnesses"][0])

    def test_impossible_static_domain_and_unknown_types(self):
        cases = [
            ("property int x where 5 < x < 6", "impossible property range"),
            ("property int x where x > 2147483647", "impossible property range"),
            ("property x; property y; assert x+y == y+x", "cannot infer type"),
            ("property x = one_of()", "nonempty domain"),
            ("property x = one_of(1, x)", "literal alternatives"),
            ("property x = sampled_from([])", "nonempty domain"),
            ("property bool x; pin y=true", "unknown"),
            ("property x = one_of(1,2); pin x=3", "not a one_of alternative"),
            ("property int n where n < 8; pin n=8", "outside the property range"),
            ("property int n; pin n=0,n=1", "duplicate"),
            ("property int n; if true { pin n=1 }", "directly in the test body"),
        ]
        for body, message in cases:
            with self.subTest(body=body):
                self.reject('test "bad" { ' + body + ' }\nprint(1)', message)

    def test_filters_and_dependent_impossible_domain_are_diagnosed(self):
        cases = [
            ("property int n; assume n != n", "too many cases discarded"),
            ("property int n; property int j where n < j < n", "impossible draw"),
            ("property int n; pin n=5; assume n != 5", "pin rejected"),
            ("assume false", "fixed case rejected"),
        ]
        for body, message in cases:
            with self.subTest(body=body):
                self.source('test "unsatisfied" { ' + body + ' }\n')
                result = self.command("test", status=1)
                self.assertIn(message.encode(), result.stderr)
                self.assertIn(b"main.q:1", result.stderr)

    def test_precondition_violation_is_a_failure(self):
        self.source("""positive(int value) requires value > 0 { return value }
test "boundary" { property int x; pin x=0; assert positive(x) > 0 }
""")
        result = self.command("test", status=1)
        self.assertIn(b"PreconditionFailed", result.stderr)
        self.assertIn(b"pinned case", result.stderr)
        self.assertNotIn(b"discard", result.stderr)

    def test_controls_are_strict(self):
        self.source(RANGE)
        for args in [
            ("--cases", "0"), ("--cases", "1", "--cases", "2"), ("--cases=10000001",),
            ("--seed", "-1"), ("--seed=18446744073709551616",), ("--seed", "1", "--fresh-seed"),
            ("--budget=0s",), ("--budget=5hours",), ("--budget=xyz",), ("--search", "random"),
            ("--test", ""), ("--replay", "not_an_id"), ("--replay", "0" * 64, "--no-cache")
        ]:
            with self.subTest(args=args):
                self.command("test", *args, status=1)

    def test_regular_source_rejects_test_statements(self):
        for statement in ["property int x", "assume true", 'event "x"', 'note "x"', "pin n=1"]:
            with self.subTest(statement=statement):
                self.reject("work() { " + statement + " }\nprint(1)", "requires a test")

    def test_generation_ignores_random_slot(self):
        self.source("""test "independent" (rand=(){return 42}, cases=24) {
    property int x where 0 <= x < 4
    if x == 0 { event "zero" }
    assert rand() == 42
}
""")
        result = self.command("test", "--fresh-seed")
        seed = re.search(rb"seed (\d+)", result.stdout)[1].decode()
        self.assertEqual(result.stdout, self.command("test", "--seed", seed).stdout)
        self.assertIn(b"event zero:", result.stdout)
