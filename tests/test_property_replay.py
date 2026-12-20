import json
import re

from support import CompilerCase


BOUNDARY = """test "boundary" {
    property int n where 1 <= n <= 200
    note f"selected {n}"
    assert n < 99
}
test "other" { print("unrelated") }
"""


class Replay(CompilerCase):
    def save(self, source=BOUNDARY, *args):
        self.source(source)
        result = self.command("test", "--seed", "123", *args, status=1)
        match = re.search(rb"--replay ([0-9a-f]{64})", result.stderr)
        self.assertIsNotNone(match, result.stderr)
        return match[1].decode(), result

    def test_exact_replay_and_automatic_regression(self):
        token, failure = self.save()
        self.assertIn(b"selected 99", failure.stderr)
        explicit = self.command("test", "--replay", token, status=1)
        self.assertNotIn(b"unrelated", explicit.stdout)
        self.assertIn(b"exact replay", explicit.stderr)
        self.assertIn(b"replayed case", explicit.stderr)
        self.assertIn(b"selected 99", explicit.stderr)
        self.assertNotIn(b"--replay", explicit.stderr)
        previous = self.command("test", "--cases=1", "--seed=456", status=1)
        self.assertIn(b"exact replay", previous.stderr)
        self.assertIn(b"selected 99", previous.stderr)
        self.assertIn(b"unrelated", previous.stdout)

    def test_changed_build_replays_compatible_input(self):
        token, _ = self.save()
        self.source("\n\n" + BOUNDARY.replace("n < 99", "n <= 200"))
        fixed = self.command("test", "--replay", token)
        self.assertIn(b"regression on changed build", fixed.stderr)
        self.assertNotIn(b"exact replay", fixed.stderr)
        self.assertNotIn(b"selected", fixed.stderr)
        self.assertNotIn(b"unrelated", fixed.stdout)
        self.assertIn(b"1 replayed", fixed.stdout)
        report = json.loads(self.command("cover", "--replay", token, "--format=json").stdout)
        self.assertEqual(report["cases"], 1)
        self.assertEqual(report["tests"], 1)

    def test_edited_static_domain_is_reported_and_skipped(self):
        token, _ = self.save()
        self.source(BOUNDARY.replace("n <= 200", "n <= 10"))
        for args, code in [(("--replay", token), 1), ((), 0)]:
            result = self.command("test", *args, status=code)
            self.assertIn(b"domain changed at choice 1", result.stderr)
            self.assertNotIn(b"exact replay", result.stderr)

    def test_dynamic_domain_divergence_names_first_choice(self):
        source = """test "dynamic" {
    property int x where 1 <= x <= 5
    limit = x + 5
    property int y where 0 <= y <= limit
    assert y < 2
}
"""
        token, _ = self.save(source)
        self.source(source.replace("x + 5", "x + 6"))
        result = self.command("test", "--replay", token, status=1)
        self.assertIn(b"execution diverged at choice 2", result.stderr)

    def test_reordered_alternatives_are_not_rebound(self):
        source = 'test "sample" { property op = one_of("push","pop"); assert op == "pop" }\n'
        token, _ = self.save(source)
        self.source(source.replace('"push","pop"', '"pop","push"'))
        result = self.command("test", "--replay", token, status=1)
        self.assertIn(b"generator changed at choice 1", result.stderr)

    def test_sequences_are_replayed_as_typed_choices(self):
        source = """test "typed" {
    property str s = text("a-z", min_len=2, max_len=15)
    property xs = list(int, min_len=1, max_len=20)
    property int i where 0 <= i < xs.len()
    assert s.len() < 4 && xs[i] < 50
}
"""
        token, failure = self.save(source)
        result = self.command("test", "--replay", token, status=1)
        self.assertEqual(failure.stderr.split(b"    s = ")[1], result.stderr.split(b"    s = ")[1])
        self.source(source.replace('"a-z"', '"a-y"'))
        incompatible = self.command("test", "--replay", token, status=1)
        self.assertIn(b"generator changed", incompatible.stderr)

    def test_replay_scope_target_and_integrity(self):
        token, _ = self.save()
        second = self.work / "second.q"
        second.write_text(BOUNDARY)
        unrelated = self.command("test", "second.q", "--replay", token, status=1)
        self.assertIn(b"unavailable for this project", unrelated.stderr)
        for option in ["--cpu=zen5", "--target=v2", "--target=v3"]:
            result = self.command("test", option, "--replay", token, status=1)
            self.assertIn(b"target changed", result.stderr)
        for path in (self.work / "cache").rglob("*"):
            if path.is_file() and b"QSTP" in path.read_bytes():
                data = bytearray(path.read_bytes())
                data[-1] ^= 4
                path.write_bytes(data)
        result = self.command("test", "--replay", token, status=1)
        self.assertIn(b"unavailable", result.stderr)
        self.assertNotIn(b"unrelated", result.stdout)

    def test_no_cache_disables_saved_cases(self):
        self.source(BOUNDARY)
        initial = self.command("test", "--no-cache", status=1)
        self.assertNotIn(b"--replay", initial.stderr)
        self.assertFalse((self.work / "cache").exists())
        token, _ = self.save()
        clean = self.command("test", "--no-cache", "--cases", "1")
        self.assertNotIn(b"replayed", clean.stdout)
        self.command("cache", "clean")
        result = self.command("test", "--replay", token, status=1)
        self.assertIn(b"unavailable", result.stderr)

    def test_uncontrolled_effects_never_claim_exact_replay(self):
        self.source('test "effect" { property int n; print(n); assert false }\n')
        result = self.command("test", status=1)
        self.assertIn(b"external effects", result.stderr)
        self.assertNotIn(b"--replay", result.stderr)
        self.assertEqual(result.stdout.count(b"0\n"), 1)
