import json
import re

from support import CompilerCase


COMPOSITE = """dataclass Point {
    int x
    str label
}
test "words" {
    property words = list(str, min_len=2, max_len=12)
    assert 2 <= words.len() <= 12
    total = 0
    for s in words { total += s.len() }
    assert total <= 100
}
test "points" {
    property list(Point) points where 1 <= points.len() <= 15
    assert 1 <= points.len() <= 15
    assert points[0].label.len() <= 100
    copy_points = copy(points)
    assert copy_points[0].x == points[0].x
}
test "matrix" {
    property matrix = list(list(int), min_len=2, max_len=7)
    assert 2 <= matrix.len() <= 7
    total = 0
    for row in matrix { total += row.len() }
    assert total <= 100
}
test "deep" (size=40) {
    property list(list(list(list(utf16)))) a
    total = 0
    for b in a {
        for row in b {
            for items in row {
                for word in items {
                    assert utf16(utf8(word)) == word
                    total += word.len()
                }
            }
        }
    }
    assert total <= 40
}
"""


class PropertyNested(CompilerCase):
    def test_nested_draws_split_collection_budget(self):
        self.source(COMPOSITE)
        for target in ("v1", "v3"):
            result = self.command("test", "--cases=128", "--target=" + target)
            self.assertEqual(result.stdout.count(b"128 cases, 0 pinned, 0 discarded"), 4)
        data = json.loads(self.command("fuzz", "--cases=96", "--seed=777", "--format=json").stdout)
        self.assertEqual(data["cases"], 384)
        self.assertTrue(all(item["discarded"] == 0 for item in data["search"]))

    def test_nested_draws_are_checked_and_queryable_outside_tests(self):
        self.source(COMPOSITE)
        self.command("check")
        self.command("explicit", "--level", "all")
        rows = json.loads(self.command("query", "--format=json", "select name, kind from tests").stdout)
        self.assertEqual({item["name"] for item in rows}, {"words", "points", "matrix", "deep"})
        self.assertTrue(all(item["kind"] == "property" for item in rows))

    def test_registered_generator_for_list_elements_and_cow_update(self):
        self.source("""dataclass Item { int number; str label }
property_generator Item {
    property int n where 0 <= n <= 10
    return Item(n, "valid")
}
test "elements" {
    property records = list(Item, min_len=3, max_len=10)
    for row in records {
        assert 0 <= row.number <= 10
        assert row.label == "valid"
    }
    changed = copy(records)
    changed[0] = Item(11, "changed")
    assert changed[0].label == "changed"
    assert records[0].label == "valid"
}
""")
        self.command("test", "--cases=64")
        self.command("cover", "--cases=32")

    def test_nested_trace_preserves_item_boundaries_and_replays(self):
        self.source("""test "shrink" {
    property words = list(ascii, min_len=2, max_len=10)
    assert words[0].len() == 0
}
""")
        failed = self.command("test", "--seed=11", "--cases=25", status=1)
        token = re.search(rb"--replay ([a-f0-9]{64})", failed.stderr)[1].decode()
        replayed = self.command("test", "--replay", token, status=1)
        for result in (failed, replayed):
            self.assertIn(b"words.len() = 2", result.stderr)
            self.assertIn(b'words[] = "\\x00"', result.stderr)
            self.assertIn(b'words[] = ""', result.stderr)
        self.assertIn(b"exact replay", replayed.stderr)

    def test_bounded_outer_list_does_not_generate_implicit_inner_payloads_at_size_zero(self):
        self.source("""test "empty" (size=0) {
    property words = list(utf8, min_len=3, max_len=3)
    property list(list(int16)) xs where xs.len() == 2
    assert words.len() == 3
    assert words[2].len() == 0
    assert xs.len() == 2
    assert xs[1].len() == 0
}
""")
        self.command("fuzz", "--cases=32")
