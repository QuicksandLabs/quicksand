from support import CompilerCase


class ContextualLiterals(CompilerCase):
    def test_integer_boundaries(self):
        for width in (8, 16, 32, 64):
            for unsigned in (False, True):
                low = 0 if unsigned else -(1 << (width - 1))
                high = low + (1 << width) - 1
                for mode in ("", "wrap "):
                    ty = f"{mode}{'u' if unsigned else ''}int{width}"
                    code = []
                    expected = []
                    for i, literal in enumerate((low, high, 0, 1)):
                        code.append(f"""
pick{i}({ty} x, bool flag) {{
    a = {literal} if flag else x
    b = x if flag else {literal}
    c = match flag {{ true => {literal} false => x }}
    d = match flag {{ false => x true => {literal} }}
    print(a, b, c, d, sizeof(a), sizeof(b), sizeof(c), sizeof(d), {literal} <= x, x < {literal})
}}""")
                        for x in (low, high):
                            for flag in (True, False):
                                code.append(f"pick{i}({x}, {str(flag).lower()})")
                                a, b = (literal, x) if flag else (x, literal)
                                expected.append(f"{a} {b} {a} {a} " + f"{width // 8} " * 4 +
                                                f"{literal <= x} {x < literal}".lower())
                    with self.subTest(type=ty):
                        self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_typed_fallbacks(self):
        self.output("""
unsigned_choice(uint64 x) { return ilog2(x) ?? 0 }
signed_choice(wrap int8 x) { return isqrt(x) ?? -1 }
print(unsigned_choice(8), unsigned_choice(0), sizeof(unsigned_choice(8)))
print(signed_choice(16), signed_choice(-1), sizeof(signed_choice(-1)))
list(uint64) empty = []
print(empty.min() ?? 0xffff_ffff_ffff_ffff)
""", "3 0 8\n4 -1 1\n18446744073709551615\n")

    def test_conditions_evaluate_only_the_selected_arm(self):
        self.output("""
side(uint64 n) { print(n); return n }
pick(int n) {
    a = 18446744073709551615 if n == 1 else side(7)
    b = side(8) if n == 1 else 0xffffffffffffffff
    print(a, b)
}
pick(1)
pick(2)
""", "8\n18446744073709551615 8\n7\n7 18446744073709551615\n")

    def test_integer_joins(self):
        self.output("""
choices(wrap int8 x, bool flag) {
    a = -128 if flag else x
    b = x if flag else 127
    print(a, b, a - 1, b + 1)
}
choices(7, true)
choices(8, false)
int8 x = 0
print(300 if true else x, x if false else -129)
""", "-128 7 127 8\n8 127 7 -128\n300 -129\n")

    def test_outcome_joins_in_either_order(self):
        self.output("""
choose(uint64 n) {
    first = match ilog2(n) { none => 18446744073709551615 ok(v) => v }
    second = match ilog2(n) { ok(v) => v none => 0xffff_ffff_ffff_ffff }
    print(first, second, sizeof(first), sizeof(second))
}
choose(0)
choose(16)
""", "18446744073709551615 18446744073709551615 8 8\n4 4 8 8\n")

    def test_guarded_match_join(self):
        self.output("""
union Entry { Empty(); Item(wrap int8 value) }
show(Entry item) {
    value = match item {
        Empty => -128
        Item(n) if n > 0 => n
        Item(_) => 127
    }
    print(value, value + 1, sizeof(value))
}
show(Item(8))
show(Item(-8))
show(Empty())
""", "8 9 1\n127 -128 1\n-128 -127 1\n")

    def test_lifetime_for_string_joins(self):
        self.output(r"""
data(int n) {
    return match n % 3 {
        0 => "raw\x00data"
        1 => str(n) + "!"
        _ => "end"
    }
}
for i in 0..10000 {
    s = data(i)
    if i % 3 == 0 { assert s.len() == 8 }
}
print(data(3), data(4), data(5))
""", "raw\x00data 4! end\n")

    def test_comparison_and_membership(self):
        self.output("""
large(uint64 x) {
    list(uint64) values = [x, 0]
    print(x == 18446744073709551615, 0xffff_ffff_ffff_ffff == x)
    print(0 in values, 18446744073709551615 not in values)
    print(0 <= x <= 18446744073709551615)
}
large(18446744073709551615)
large(8)
wrap uint8 x = 65
print('A' == x, x == 'A', x < 255, 0 <= x)
print(97 in "abc", 98 not in "abc")
""", "true true\ntrue false\ntrue\nfalse false\ntrue true\ntrue\ntrue true true true\ntrue false\n")

    def test_chained_comparisons(self):
        self.output("""
next(uint64 n) { print(n); return n }
print(0 < next(3) < 5)
print(0 < next(0) < next(100))
print(18446744073709551615 == next(18446744073709551615))
print(0 < 3 < next(8))
""", "3\ntrue\n0\nfalse\n18446744073709551615\ntrue\n8\ntrue\n")

    def test_widening_before_arithmetic(self):
        self.output("""
int8 a = 100
uint8 b = 200
print(300 + a, a + 128, b + 256, b + -1)
print(sizeof(a + 300), sizeof(-1 + b), sizeof(b + 256))
print(sizeof(b if true else 256), sizeof(128 if false else a))
ascii prefix = "name"
utf8 name = "é" + prefix
print(name)
""", "400 228 456 199\n2 2 2\n2 2\néname\n")
        self.fails("int8 a = 127\nprint(a + 1)", "IntegerOverflow")

    def test_float_and_encoded_string_joins(self):
        self.output("""
check_ascii(ascii s) { print(s) }
check_utf8(utf8 s) { print(s) }
float x = 1.5
print(sizeof(x if true else 0.5), sizeof(0 if true else x))
print(sizeof(x if true else 16777217), sizeof(1e50 if false else x))
print(sizeof(x if true else 4294967297), sizeof(1e-50 if true else x))
ascii a = "value"
first = a if true else "other"
second = "other" if true else a
third = "é" if true else a
check_ascii(first)
check_ascii(second)
check_utf8(third)
""", "4 4\n8 8\n8 8\nvalue\nother\né\n")

    def test_invalid_literals_and_joins(self):
        cases = [
            ("uint64 x = 1\nprint(ilog2(x) ?? -1)", "incompatible types"),
            ("uint64 x = 1\nprint(18446744073709551616 == x)", "outside the 64-bit range"),
            ("int8 x = 1\nint8 y = x if false else 128", "does not fit"),
            ("wrap int x = 1\ny = 2\nprint(x if true else y)", "incompatible types"),
            ("wrap int x = 1\ny = 2\nprint(x == y)", "incompatible types"),
            ("float x = 0.5\nfloat y = x if false else 16777217", "exactly as float"),
            ('ascii x = "a"\nascii y = "é" if false else x', "not valid ascii"),
            ("tainted uint64 x = 1\nuint64 y = 0 if true else x", "tainted input"),
            ("tainted bool flag = false\nint x = 0 if flag else 1", "tainted input"),
        ]
        for source, diagnostic in cases:
            with self.subTest(source=source):
                self.reject(source, diagnostic)
