import json
import re

from support import CompilerCase


MAIL = """property_generator str label(int maximum) {
    property str s = text("a-z0-9", min_len=1, max_len=maximum)
    return s
}
property_generator str address() {
    property str local = text("a-z0-9._%+-", min_len=1, max_len=64)
    property host = label(20)
    property str tld = text("a-z", min_len=2, max_len=6)
    return f"{local}@{host}.{tld}"
}
test "addresses" {
    property addr = address()
    assert addr.len() >= 6
}
"""


PAIR = """property_generator (list(int), int) list_and_index() {
    property xs = list(int, min_len=1, max_len=20)
    property int i where 0 <= i < xs.len()
    return (xs, i)
}
test "pairs" {
    property pair = list_and_index()
    assert pair.1 < pair.0.len()
}
"""


class PropertyGenerators(CompilerCase):
    def test_composed_generator_and_depended_tuple(self):
        self.source(MAIL + PAIR + 'print("ordinary")\n')
        expected = self.command("test").stdout
        self.assertEqual(expected.count(b"100 cases"), 2)
        self.assertEqual(expected, self.command("test").stdout)
        self.assertEqual(expected, self.command("test", "--no-cache").stdout)
        report = json.loads(self.command("cover", "--format=json").stdout)
        self.assertEqual(report["cases"], 200)
        self.assertEqual(self.command("run").stdout, b"ordinary\n")
        self.assertNotIn(b"rt_trial", self.command("build", "--asm").stdout)
        self.command("fmt")
        self.assertEqual(self.command("test").stdout, expected)

    def test_generators_replay_with_unrelated_generators_filtered_out(self):
        source = MAIL + PAIR.replace("pair.1 < pair.0.len()", "pair.0.len() < 4")
        self.source(source)
        first = self.command("test", status=1)
        token = re.search(rb"--replay ([0-9a-f]{64})", first.stderr)[1].decode()
        replay = self.command("test", "--replay", token, status=1)
        self.assertIn(b"exact replay", replay.stderr)
        self.assertNotIn(b"addresses", replay.stdout)
        self.assertIn(b"xs = [0, 0, 0, 0]", replay.stderr)

    def test_generator_fields_and_filters(self):
        self.source("""dataclass Port { int value }
property_generator Port {
    property int n where 1 <= n <= 65535
    return Port(n)
}
property_generator int positive(int limit) {
    property int x where 0 <= x <= limit
    assume x != 0
    event "nonzero"
    return x
}
test "default" {
    property Port port
    assert 1 <= port.value <= 65535
}
test "arguments" {
    property int x = positive(20)
    assert 1 <= x <= 20
}
""")
        result = self.command("test")
        self.assertIn(b"PASS default", result.stdout)
        self.assertIn(b"event nonzero: 100", result.stdout)
        self.assertRegex(result.stdout, rb"PASS arguments .* [1-9]\d* discarded")
        report = json.loads(self.command("cover", "--format=json").stdout)
        self.assertEqual(report["cases"], 200)
        self.assertEqual([r["hits"] for r in report["coverage"] if r["kind"] == "event"], [100])

    def test_recursive_structures_and_tag_payloads(self):
        self.source("""dataclass Pair { int x; str s }
dataclass Outer { Pair pair; bool flag }
union Color { Red, Green(int strength), Blue(str label) }
test "records" {
    property Outer row
    assert row.pair.s.len() <= 100
    property (bool,int) tup
    assert tup.1 == tup.1
}
test "tagged" {
    property Color c
    match c {
        Red => { event "red" }
        Green(x) => { assert x == x; event "green" }
        Blue(label) => { assert label.len() <= 100; event "blue" }
    }
}
""")
        result = self.command("test")
        self.assertEqual(result.stdout.count(b"PASS"), 2)
        counts = list(map(int, re.findall(rb"event \w+: (\d+)", result.stdout)))
        self.assertEqual(sum(counts), 100)
        self.assertTrue(all(counts))
        report = json.loads(self.command("cover", "--format=json").stdout)
        self.assertEqual(report["cases"], 200)

    def test_constructor_precondition_filters_only_automatic_construction(self):
        source = """class Positive {
    int positive
    Positive(int x) requires x > 0 { positive = x }
}
"""
        self.source(source + """test "generated" {
    property Positive item
    assert item.positive > 0
}
""")
        result = self.command("test")
        self.assertRegex(result.stdout, rb"[1-9]\d* discarded")
        self.source(source + """test "explicit" {
    property int x
    pin x=0
    item = Positive(x)
    assert item.positive > 0
}
""")
        failure = self.command("test", status=1)
        self.assertIn(b"PreconditionFailed", failure.stderr)

    def test_generator_cannot_escape_into_production(self):
        self.reject(MAIL + "print(address())\n", "requires a test or generator")
        self.reject("property_generator int g() { pin x=5; property int x; return x }\nprint(1)", "test body")
        self.reject("property_generator int main() { return 3 }\n", "cannot be main")
        self.reject("property_generator f() { return true }\nprint(1)", "explicit result type")
        self.reject("property_generator int g() { return g() }\nprint(1)", "finite base case")

    def test_failing_generator_has_a_reproducible_input(self):
        self.source("""property_generator int less_than() {
    property int n where 0 <= n <= 100
    note f"n was {n}"
    assert n < 50
    return n
}
test "fails inside" {
    property x = less_than()
    assert x < 50
}
""")
        result = self.command("test", status=1)
        self.assertIn(b"n = 50", result.stderr)
        self.assertIn(b"n was 50", result.stderr)
        self.assertIn(b"AssertionFailed", result.stderr)
