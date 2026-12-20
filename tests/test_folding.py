import random

from support import CompilerCase


class FoldingTests(CompilerCase):
    def test_compile_time_faults(self):
        for expression, reason in [
            ("abs(-2147483648)", "IntegerOverflow"),
            ("gcd(-2147483648, 0)", "IntegerOverflow"),
            ("pow_mod(5, -1, 0)", "DivisionByZero"),
            ("7 / (1 - 1)", "DivisionByZero"),
            ("floordiv(3.5, -0.0)", "DivisionByZero"),
            ("-7.0 % 0.0", "DivisionByZero"),
            ("(wrap int) 8 % 0", "DivisionByZero"),
            ("((int8) 64) * 2", "IntegerOverflow"),
            ("(int) (1.0 / 0.0)", "CastOutOfRange"),
            ('"abc"[3]', "OutOfBounds"),
            ('"x"[-2]', "OutOfBounds"),
            ('""[0]', "OutOfBounds"),
            ('"abc"[0 - 1]', "OutOfBounds"),
        ]:
            with self.subTest(expression=expression):
                self.reject(f"print({expression})", "constant expression failed with " + reason)

    def test_folding_preserves_source_and_unevaluated_operands(self):
        self.reject("let day = 24 * 60 * 60\nlet large = day * 20000\nprint(large * 2)",
                    ":3:13: error: constant expression failed with IntegerOverflow")
        self.reject('if false { print(7 / 0) }', "DivisionByZero")
        self.reject('match 7 / 0 { panic(_) => {} }', "DivisionByZero")
        self.output("""
comptime if false { print(7 / 0) }
print(sizeof(7 / 0), sizeof((int8) 300), sizeof(abs(-2147483648)), sizeof("a"[3]))
""", "8 1 4 1\n")

    def test_runtime_panics_are_still_catchable(self):
        for declaration, expr, reason in [
            ("int x = 2147483647", "x + 1", "IntegerOverflow"),
            ("int x = -2147483648", "x - 1", "IntegerOverflow"),
            ("int x = -2147483648", "floordiv(x, -1)", "IntegerOverflow"),
            ("int x = -2147483648", "abs(x)", "IntegerOverflow"),
            ("int x = 31", "1 << x", "IntegerOverflow"),
            ("int x = 32", "1 << x", "InvalidShift"),
            ("int x = -1", "1 >> x", "InvalidShift"),
            ("int x = 50", "0 << x", "InvalidShift"),
            ("int x = 128", "(int8) x", "CastOutOfRange"),
            ("int x = -1", "(char) x", "CastOutOfRange"),
            ("double x = 0.0 / 0.0", "(int) x", "CastOutOfRange"),
            ("double x = 1e200", "(int64) x", "CastOutOfRange"),
            ("double x = -0.0", "floordiv(7.0, x)", "DivisionByZero"),
            ("double x = 0.0", "7.0 % x", "DivisionByZero"),
            ("int x = -1", '"a"[x]', "OutOfBounds"),
        ]:
            with self.subTest(expression=expr, declaration=declaration):
                self.output(f"{declaration}\nmatch {expr} {{ panic(e) => print(e) }}", reason + "\n")

    def test_known_conditions_and_typed_results(self):
        self.output("""
let x = 42 if true else 3.5
let y = 4 if false else (int8) 17
let label = "linux" if target.vector.bytes == 32 else "other"
prove assert x == 42.0 && y == 17
prove assert label == "linux"
print(comptime x, comptime y, comptime label)
""", "42.0 17 linux\n")
        self.reject("let x = 0 if true else 7\nprint(floordiv(9, x))", "DivisionByZero")

    def test_text_bytes_and_search(self):
        self.output(r"""
let x = "a\0a\0é"
prove assert x.len() == 6 && x[-1] == 169 && x[4] == 195
prove assert x.startswith("a\0") && x.endswith("é")
prove assert "\0a" in x && "aé" not in x
prove assert x < "a\0a\0ê" && x > "a\0"
print(comptime x.count("a\0"), comptime x.index("é"), comptime x[1])
print(x.count(""), x.index(""), "".index(""), x.index("not found") ?? -1)
print("aaaa".count("aa"), "aaa".count("aa"), "".startswith(""), "".endswith(""))
""", "2 4 0\n7 0 0 -1\n2 1 true true\n")

    def test_folded_and_runtime_search_match_bytes(self):
        rng = random.Random(399312)
        expressions = ['a == b', 'a != b', 'a < b', 'a <= b', 'a > b', 'a >= b',
                       'a.startswith(b)', 'a.endswith(b)', 'b in a', 'b not in a',
                       'a.count(b)', 'a.index(b) ?? -1']
        program = [f"check(str a, str b) {{ print({', '.join(expressions)}) }}"]
        expected = []
        for i in range(50):
            a = bytes(rng.choices(range(256), k=rng.randrange(130)))
            b = a[:i] if i % 3 == 0 else a[i:i+5] if i % 3 == 1 else rng.randbytes(i)
            literals = ['"' + ''.join(f'\\x{x:02x}' for x in value) + '"' for value in [a, b]]
            program.extend([f"check({', '.join(literals)})", "if true {", f"let a = {literals[0]}",
                            f"let b = {literals[1]}", f"print({', '.join(expressions)})", "}"])
            values = [a == b, a != b, a < b, a <= b, a > b, a >= b, a.startswith(b),
                      a.endswith(b), b in a, b not in a, a.count(b), a.find(b)]
            expected.extend([' '.join(map(str, values)).lower()] * 2)
        self.output("\n".join(program), "\n".join(expected) + "\n")
