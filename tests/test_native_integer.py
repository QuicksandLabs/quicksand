import math
import random

from support import CompilerCase


class IntegerHelpers(CompilerCase):
    def test_scalar_kernel_arguments_and_results_have_no_value_helper(self):
        self.source("""
noinline work(int n,int e,int m) {
    edi int x = n
    r8d int y = e
    r9d int z = m
    result = pow_mod(x,y,z) ?? -1
    return result + x + y + z
}
noinline calc(double a,double b,double c) { return fma(a,b,c) }
print(work(2,10,17),work(2,-1,17),calc(1.5,2.0,0.25))
match work(2,3,0) {ok(v)=>print(v) panic(e)=>print(e)}
""")
        expected = b"33 17 3.25\nDivisionByZero\n"
        for target in ("v1", "v2", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target).stdout, expected)
                listing = self.command("build", "--target=" + target, "--asm", "--no-cache").stdout
                self.assertIn(b"<rt_pow_mod_native>", listing)
                self.assertNotIn(b"<rt_pow_mod>", listing)
                self.assertNotIn(b"<rt_fma>", listing)
                if target != "v3":
                    self.assertIn(b"<rt_fma_native>", listing)

    def test_wrapping_qualifier_conversion_keeps_signed_value(self):
        self.source("""
int32 x = int32.parse(read_line(stdin))
wrap int32 w = (wrap int32)x
print((int64)w, w + 1, (wrap uint32)x)
""")
        for text, expected in (
            (b"-2147483648\r\n", b"-2147483648 -2147483647 2147483648\n"),
            (b"+2147483647", b"2147483647 -2147483648 2147483647\n"),
            (b"-1\n", b"-1 0 4294967295\n"),
        ):
            with self.subTest(text=text):
                self.assertEqual(self.command("run", stdin=text).stdout, expected)
        for text in (b"2147483648\n", b"+\n", b" 1\n"):
            with self.subTest(text=text):
                result = self.command("run", stdin=text, status=1)
                self.assertIn(b"InvalidInteger", result.stderr)

    def test_small_stdin_integer_reads_keep_line_recovery(self):
        self.source("""
read() { return int.parse(read_line(stdin, max=2)) }
for i in 1..5 {
    match read() {ok(v) => print(v) none => print("eof") err(e) => print(e)}
}
""")
        result = self.command("run", stdin=b"123\r\n-2\r\n+\n1")
        self.assertEqual(result.stdout, b"TooLong\n-2\nInvalidInteger\n1\neof\n")

    def test_arithmetic_modes(self):
        rng = random.Random(606463)
        for width in (8, 16, 32, 64):
            for signed in (False, True):
                ty = f"{'' if signed else 'u'}int{width}"
                start = -(1 << (width - 1)) if signed else 0
                end = start + (1 << width) - 1
                samples = [start, start + 1, 0, 1, 2, end - 1, end]
                if signed:
                    samples.extend([-1, -2])
                pairs = [(x, y) for x in samples for y in samples]
                pairs += [(rng.randint(start, end), rng.randint(start, end)) for _ in range(64)]
                code = [f"modes({ty} x, {ty} y) {{"]
                for op in ("add", "sub", "mul"):
                    code.append(f'match checked_{op}(x, y) {{ ok(v) => print(v) none => print("none") }}')
                    code.append(f"print(saturating_{op}(x, y), wrapping_{op}(x, y))")
                code.append("}")
                expected = []
                for a, b in pairs:
                    code.append(f"modes({a}, {b})")
                    for result in (a + b, a - b, a * b):
                        expected.append(str(result) if start <= result <= end else "none")
                        expected.append(f"{min(end, max(start, result))} {(result - start) % (1 << width) + start}")
                with self.subTest(ty=ty):
                    self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_gcd_absolute_value_and_powers(self):
        rng = random.Random(39775)
        for width in (8, 16, 32, 64):
            for signed in (False, True):
                ty = f"{'' if signed else 'u'}int{width}"
                start = -(1 << (width - 1)) if signed else 0
                end = start + (1 << width) - 1
                samples = [start, start + 1, 0, 1, 2, end - 1, end]
                if signed:
                    samples.extend([-1, -2])
                cases = [(x, y, z) for x in samples for y in samples for z in [start, 0, end]]
                cases += [(rng.randint(start, end), rng.randint(0, end), rng.randint(start, end))
                          for _ in range(80)]
                code = ["#import <math> as m", f"check({ty} x, {ty} y, {ty} z) {{", """
    match m.gcd(x, y) { ok(v) => print(v) panic(e) => print(e) }
    match m.abs(x) { ok(v) => print(v) panic(e) => print(e) }
    match m.pow_mod(x, y, z) { ok(v) => print(v) none => print("none") panic(e) => print(e) }
}"""]
                expected = []
                for x, y, z in cases:
                    code.append(f"check({x}, {y}, {z})")
                    for value in [math.gcd(x, y), abs(x)]:
                        expected.append(str(value) if value <= end else "IntegerOverflow")
                    expected.append("DivisionByZero" if not z else "none" if y < 0 else str(pow(x, y, z)))
                with self.subTest(ty=ty):
                    self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_integer_roots_near_squares(self):
        rng = random.Random(920479)
        for ty, high in [("int", 2**31 - 1), ("uint32", 2**32 - 1),
                         ("int64", 2**63 - 1), ("uint64", 2**64 - 1)]:
            limit = math.isqrt(high)
            roots = [1, 2, 3, limit - 1, limit]
            roots += [2**i for i in range(limit.bit_length())]
            roots += [rng.randint(1, limit) for _ in range(128)]
            values = [0, 1, high - 1, high] + [rng.randint(0, high) for _ in range(128)]
            values += [v * v + offset for v in roots for offset in (-1, 0, 1) if v * v + offset <= high]
            code = [f"roots({ty} x) {{ print(isqrt(x), ilog2(x) ?? ({ty}) 0) }}"]
            expected = []
            for n in values:
                code.append(f"roots({n})")
                expected.append(f"{math.isqrt(n)} {max(0, n.bit_length() - 1)}")
            with self.subTest(ty=ty):
                self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_domains_and_wrap(self):
        self.output("""
#from <math> import ilog2, isqrt, abs, gcd, pow_mod
check(wrap int8 x) {
    print(abs(x), gcd(0, x), isqrt(x) ?? (wrap int8) -1, ilog2(x) ?? (wrap int8) -1)
    print(checked_add(x, 1) ?? (wrap int8) 0, wrapping_add(x, 1), saturating_add(x, 1))
}
check(-128)
check(0)
check(127)
print(isqrt(-1) ?? 99, ilog2(0) ?? 99, pow_mod(2, -1, 4) ?? 99)
print(gcd(-54, 24), gcd(0, 0), pow_mod(-7, 3, -13), pow_mod(0, 0, 1))
""", "-128 -128 -1 -1\n-127 -127 -127\n0 0 0 -1\n1 1 1\n127 127 11 6\n0 -128 127\n"
     "99 99 99\n6 0 -5 0\n")

    def test_constant_mode_and_runtime_agreement(self):
        self.output("""
int8 a = wrapping_mul(127, 3)
uint8 b = saturating_add(255, 1)
int16 c = checked_sub(0, 3)
print(a, b, c, isqrt(9223372036854775807), ilog2(1024))
print(saturating_mul(-2147483648, -1), checked_add(2147483647, 1) ?? 77)
v = -0.0
print(abs(v), abs(-7.25), abs(-0.0))
""", "125 255 -3 3037000499 10\n2147483647 77\n0.0 7.25 0.0\n")

    def test_order_and_unhandled_failure(self):
        self.output("""
mark(int n) { print(n); return n }
print(pow_mod(mark(2), mark(5), mark(7)))
print(checked_add(mark(8), mark(9)))
""", "2\n5\n7\n4\n8\n9\n17\n")
        self.source("x = 2147483647\nprint(checked_add(x, 1))")
        failure = self.command("run", status=1)
        self.assertIn(b"none at line 2\n", failure.stderr)
        self.fails("x = -2147483648\nprint(abs(x))", "IntegerOverflow")
        self.fails("n = 0\nprint(pow_mod(-5, 3, n))", "DivisionByZero")

    def test_invalid_calls(self):
        self.reject("print(isqrt(true))", "numeric operands")
        self.reject("print(abs(true))", "numeric operands")
        self.reject("print(gcd(3))", "requires 2 arguments")
        self.reject("print(pow_mod(2, 3))", "requires 3 arguments")
        self.reject('print(saturating_add("a", "b"))', "integer operands")
        self.reject("print(checked_add(int2(1, 2), int2(3, 4)))", "integer operands")
        self.reject("wrap int a = 1\nb = 2\nprint(wrapping_add(a, b))", "incompatible types")
