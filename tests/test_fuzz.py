import json
import re

from support import CompilerCase


RARE = """interesting(int x) {
    return x == 123456789
}
test "numeric" {
    property int x
    assert !interesting(x)
}
test "fixed" { assert true }
"""

CLAMP = """clamp(int x, int low, int high) {
    return low if x < low else high if x > high else x
}
test "fixed" { assert true }
test "choices" {
    property int low where 10 <= low <= 100
    property int high where low <= high
    property x
    pin x = 5, low = 11, high = 12
    y = clamp(x, low, high)
    assert low <= y <= high
    event "clamped"
}
"""


class Fuzz(CompilerCase):
    def report(self, *args, status=0):
        result = self.command("fuzz", "--format=json", *args, status=status)
        data = json.loads(result.stdout)
        self.assertEqual(data["suite"], "fuzz")
        for search in data["search"]:
            self.assertLessEqual(search["observed_goals"], search["reachable_goals"])
            steps = search["coverage_over_time"]
            counts = [step["goals"] for step in steps]
            self.assertEqual(sorted(counts), counts)
            self.assertEqual(sum(op["attempts"] for op in search["operators"]), search["generated"])
        return data, result

    def test_guided_search_uses_comparison_constant_and_confirms_failure(self):
        self.source(RARE)
        args = ("numeric", "--toward", "interesting", "--cases", "24", "--seed", "11", "--no-cache")
        data, result = self.report(*args, "--report", status=1)
        self.assertIn(b"x = 123456789", result.stderr)
        self.assertIn(b"first confirmed failure", result.stderr)
        search, = data["search"]
        self.assertEqual(search["policy"], "guided")
        self.assertEqual(search["target"], "interesting")
        self.assertTrue(search["failed"])
        self.assertTrue(search["reached"])
        self.assertTrue(search["confirmed"])
        self.assertLessEqual(search["failure_after"], 6)
        self.assertGreater(search["shrink_attempts"], 0)
        self.assertIn("comparison", {op["name"] for op in search["operators"] if op["gains"]})
        self.assertFalse((self.work / "cache").exists())

    def test_random_search_baseline_has_no_mutations(self):
        self.source(RARE)
        report, _ = self.report("numeric", "--cases=24", "--seed=11", "--search=random")
        item, = report["search"]
        self.assertEqual(item["policy"], "random")
        self.assertEqual(item["generated"], 24)
        self.assertEqual(item["reused_prefixes"], 0)
        self.assertEqual([op["name"] for op in item["operators"]], ["fresh"])

    def test_pins_fixed_cases_and_per_test_counts(self):
        self.source(CLAMP)
        report, result = self.report("--seed=18", "--cases=100", "--report")
        self.assertEqual(report["tests"], 2)
        self.assertEqual(report["cases"], 102)
        fixed, choices = report["search"]
        self.assertEqual((fixed["policy"], fixed["generated"], fixed["operators"]), ("fixed", 0, []))
        self.assertIn(b"PASS fixed (fixed)", result.stderr)
        self.assertIn(b"event clamped: 101", result.stderr)
        self.assertIn(b"prefixes reused", result.stderr)
        self.assertEqual((choices["policy"], choices["generated"], choices["pinned"]), ("guided", 100, 1))
        self.assertGreater(choices["reused_prefixes"], 0)
        self.assertGreaterEqual(choices["profiles"], 2)
        self.assertEqual([m["case"] for m in choices["coverage_over_time"]], [1, 10, 100])

    def test_directed_search_explains_unreachable_target(self):
        self.source(RARE)
        report, result = self.report("fixed", "--toward=interesting", "--explain")
        self.assertFalse(report["search"][0]["reached"])
        self.assertIn(b"no call path from this test to the target", result.stderr)
        self.assertNotIn(b"PASS numeric", result.stderr)

    def test_same_seed_same_evidence_and_exploration(self):
        self.source(CLAMP)
        args = ("--seed=912", "--cases=80", "--no-cache", "--search", "guided")
        first, _ = self.report(*args)
        second, _ = self.report(*args)
        self.assertEqual(first, second)

    def test_cache_import_requires_matching_build_and_default_seed(self):
        self.source(CLAMP)
        args = ("choices", "--cases=40")

        def imported(*extra):
            info, _ = self.report(*args, *extra)
            return info["search"][0]["loaded_prefixes"]

        self.assertEqual(imported(), 0)
        self.assertGreater(imported(), 0)
        self.assertEqual(imported("--seed=35"), 0)
        self.assertEqual(imported("--fresh-seed"), 0)
        self.assertEqual(imported("--no-cache"), 0)
        self.assertEqual(imported("--search=random"), 0)
        self.source("\n" + CLAMP)
        self.assertEqual(imported(), 0)
        self.assertGreater(imported(), 0)

    def test_corrupt_corpus_is_ignored(self):
        self.source(CLAMP)
        args = ("choices", "--cases=32")
        self.report(*args)
        files = [p for p in (self.work / "cache").rglob("*") if p.is_file() and b"QSFC" in p.read_bytes()]
        self.assertEqual(len(files), 1)
        path, = files
        data = bytearray(path.read_bytes())
        data[data.index(b"QSFC") + 5] ^= 1
        path.write_bytes(data)
        report, _ = self.report(*args)
        self.assertEqual(report["search"][0]["loaded_prefixes"], 0)
        self.assertEqual(report["cases"], 33)

    def test_fuzz_coverage_available_to_query_but_failed_cases_do_not_publish(self):
        self.source(RARE)
        self.report("fixed")
        self.report("numeric", "--seed=11", "--cases=24", status=1)
        query = "select distinct suite from coverage"
        rows = json.loads(self.command("query", "--format=json", query).stdout)
        self.assertEqual(rows, [{"suite": "fuzz"}])

    def test_fuzz_replay_uses_same_case_in_test_and_fuzz(self):
        self.source(RARE)
        _, result = self.report("numeric", "--seed=11", "--cases=24", status=1)
        token = re.search(rb"--replay ([a-f0-9]{64})", result.stderr)[1].decode()
        again, replayed = self.report("--replay", token, status=1)
        self.assertIn(b"exact replay", replayed.stderr)
        self.assertEqual(again["search"][0]["policy"], "replay")
        self.assertEqual(again["search"][0]["replayed"], 1)
        self.assertIn(b"x = 123456789", self.command("test", "--replay", token, status=1).stderr)

    def test_all_mutations_respect_dynamic_domains_and_sequence_views(self):
        self.source("""test "dynamic" {
    property xs = list(int, min_len=1, max_len=22)
    property int i where 0 <= i < xs.len()
    property int j where i <= j < xs.len()
    property str key = text("a-z0-9", min_len=1, max_len=16)
    assert i <= j
    assert xs[j] == xs[j]
    assert 1 <= key.len() <= 16
    if key.len() > 10 { event "long" }
    if i != j { event "range" }
}
""")
        data, _ = self.report("--cases=320", "--seed=99")
        result, = data["search"]
        self.assertEqual(result["discarded"], 0)
        self.assertEqual(result["generated"], 320)
        self.assertGreaterEqual(result["profiles"], 2)
        self.assertIn("splice", {op["name"] for op in result["operators"]})

    def test_numeric_targets_across_cases(self):
        self.source("""test "limits" {
    property int n where -500 <= n <= 500
    target max(n) until 450
    target min(n) until -450
    sim.track(n)
}
""")
        data, _ = self.report("--cases=48", "--seed=8273")
        self.assertGreater(data["search"][0]["improved_objectives"], 0)
        self.assertEqual(len(data["measurements"]), 3)
        for measure in data["measurements"]:
            self.assertEqual(measure["hits"], 48)

    def test_budget_stops_new_cases(self):
        self.source(CLAMP)
        report, result = self.report("choices", "--budget=300ms")
        self.assertIn(b"time limit reached", result.stderr)
        self.assertGreater(report["search"][0]["generated"], 0)

    def test_invalid_policy_and_scope_are_diagnostics(self):
        self.source(CLAMP)
        for args, message in [
            (("--search=broken",), b"expected --search guided or random"),
            (("--search=guided", "--search=random"), b"duplicate --search"),
            (("--toward=missing",), b"unknown fuzz target"),
            (("--toward", "clamp", "--toward=clamp"), b"duplicate --toward"),
            (("absent",), b"no matching test"),
            (("--report", "--report"), b"duplicate --report"),
            (("--budget", "0s"), b"positive test duration"),
            (("--budget", "30"), b"positive test duration"),
            (("--budget", "18446744073709551615ns"), b"positive test duration"),
            (("--budget", "1ms", "--budget", "1ms"), b"duplicate --budget"),
        ]:
            with self.subTest(args=args):
                self.assertIn(message, self.command("fuzz", *args, status=1).stderr)
