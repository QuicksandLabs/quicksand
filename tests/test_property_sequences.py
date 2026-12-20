import json

from support import CompilerCase


class PropertySequences(CompilerCase):
    def test_string_widths_and_alphabet(self):
        self.source("""test "alphabet" {
    property str s = text("a-z0-9._-", min_len=1, max_len=20)
    assert 1 <= s.len() <= 20
    for ch in s {
        assert ch in "abcdefghijklmnopqrstuvwxyz0123456789._-"
    }
}
test "days" {
    property str day = sampled_from(["mon","tue","wed"])
    pin day = "tue"
    assert day == "mon" || day == "tue" || day == "wed"
    sometimes(day == "wed")
}
test "encodings" {
    property utf8 tiny where 1 <= tiny.len() <= 33
    property utf16 wide where 3 <= wide.len() <= 48
    property ascii basic
    property str raw
    assert 1 <= tiny.len() <= 33
    assert 3 <= wide.len() <= 48
    assert basic.len() <= 100
    assert raw.len() <= 100
    assert utf16(utf8(wide)) == wide
    assert utf8(utf16(tiny)) == tiny
}
""")
        for args in [(), ("--no-cache",), ("--target=v1",)]:
            result = self.command("test", *args)
            self.assertEqual(result.stdout.count(b"PASS"), 3)
            self.assertEqual(result.stdout.count(b"0 discarded"), 3)

    def test_lists_use_bounded_typed_storage_and_dependent_indices(self):
        self.source("""test "dependent" {
    property xs = list(int, min_len=1, max_len=20)
    property int i where 0 <= i < xs.len()
    before = xs[i]
    copied = copy(xs)
    copied.append(7)
    assert xs[i] == before
    assert xs.len() < copied.len()
}
test "typed" {
    property list(int8) ys where ys.len() == 15
    property list(uint64) large where 1 <= large.len() <= 9
    property list(bool) flags where flags.len() == 3
    assert ys.len() == 15
    assert 1 <= large.len() <= 9
    assert flags.len() == 3
}
""")
        result = self.command("test", "--cases=500", "--no-cache")
        self.assertEqual(result.stdout.count(b"500 cases"), 2)
        self.assertEqual(result.stdout.count(b"0 discarded"), 2)

    def test_length_bound_from_an_earlier_draw(self):
        self.source("""test "dependent" {
    property int n where 0 <= n <= 50
    property str s where s.len() == n
    property xs = list(bool, min_len=n, max_len=n)
    assert s.len() == n
    assert xs.len() == n
    sometimes(xs.len() == 50)
}
""")
        result = self.command("test")
        self.assertIn(b"100 cases", result.stdout)
        self.assertIn(b"0 discarded", result.stdout)

    def test_shrinking_preserves_bounds_and_recomputes_children(self):
        self.source("""test "string" {
    property str s = text("a-z0-9", min_len=1, max_len=20)
    assert s.len() < 6
}
test "list" {
    property xs = list(int, min_len=1, max_len=20)
    property int i where 0 <= i < xs.len()
    assert xs[i] <= 0
}
""")
        failure = self.command("test", "--no-cache", status=1)
        self.assertIn(b's = "aaaaaa"', failure.stderr)
        self.assertIn(b"xs = [1]", failure.stderr)
        self.assertIn(b"i = 0", failure.stderr)
        self.assertEqual(failure.stderr.count(b"AssertionFailed"), 2)
        self.assertNotIn(b"OutOfBounds", failure.stderr)

    def test_zero_size_and_explicit_override(self):
        self.source("""test "empty" (size=0) {
    property str x
    property list(int) xs
    property str literal = text("a-b", min_len=5, max_len=5)
    assert x.len() == 0
    assert xs.len() == 0
    assert literal.len() == 5
}
""")
        self.command("test")
        report = json.loads(self.command("cover", "--format=json").stdout)
        self.assertEqual(report["cases"], 100)

    def test_draw_tape_limit_is_not_silently_accepted(self):
        self.source("""test "limit" (cases=1) {
    property int a
    property xs = list(bool, min_len=65535, max_len=65535)
    assert a == xs.len()
}
""")
        result = self.command("test", status=1)
        self.assertIn(b"choice or diagnostic limit exceeded", result.stderr)
        self.assertNotIn(b"AssertionFailed", result.stderr)

    def test_valid_large_tape_across_multiple_pipe_buffers(self):
        self.source("""test "many" (cases=3) {
    property xs = list(int, min_len=5000, max_len=5000)
    assert xs.len() == 5000
    sim.track(xs)
}
""")
        self.command("test")
        report = json.loads(self.command("cover", "--format=json").stdout)
        self.assertEqual(report["measurements"][0]["hits"], 3)

    def test_invalid_strategy(self):
        cases = [
            ('str x = text("")', "empty property alphabet"),
            ('str x = text("z-a")', "ascending ASCII"),
            ('int x = text("a")', "requires a string"),
            ('xs = list(int, min_len=4, max_len=1)', "impossible property length"),
            ('xs = list(int, min_len=-1)', "negative minimum"),
            ('xs = list(int, max_len=65536)', "choice limit"),
            ('str x where x.len() < 0', "impossible property length"),
            ('xs = list(unknown)', "expected an element type"),
            ('xs = list(int, max_len=5, max_len=6)', "duplicate property length"),
            ('xs = list(int, 5)', "expected min_len"),
            ('xs = sampled_from(123)', "literal list"),
            ('str x = list(int)', "list strategy produces"),
        ]
        for text, message in cases:
            with self.subTest(text=text):
                self.reject('test "wrong" { property ' + text + ' }\nprint(1)', message)
