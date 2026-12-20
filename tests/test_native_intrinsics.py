import math
import os
import random
import shutil
import struct
import subprocess

from support import CompilerCase


class Intrinsics(CompilerCase):
    def variants(self, text, expected):
        self.source(text)
        for level in [1, 2, 3]:
            with self.subTest(level=level):
                result = self.command("run", f"--target=v{level}")
                self.assertEqual(result.stdout.decode(), expected)

    def test_bit_count_and_high_product(self):
        rng = random.Random(581639)
        for bits in [8, 16, 32, 64]:
            for signed in [False, True]:
                ty = f"{'' if signed else 'u'}int{bits}"
                low = -(1 << (bits - 1)) if signed else 0
                mask = (1 << bits) - 1
                high = low + mask
                inputs = [low, low + 1, 0, 1, high, high - 1, 1 << (bits - 2)]
                pairs = [(x, y) for x in inputs for y in inputs]
                pairs.extend((rng.randint(low, high), rng.randint(low, high)) for _ in range(72))
                code = [f"check({ty} x, {ty} y) {{ print(popcount(x), lzcnt(x), tzcnt(x), mulhi(x, y)) }}"]
                expected = []
                for a, b in pairs:
                    x = a & mask
                    tzcnt = (x & -x).bit_length() - 1 if x else bits
                    line = f"{x.bit_count()} {bits - x.bit_length()} {tzcnt} {(a * b) >> bits}"
                    expected.append(line)
                    code.append(f"check({a}, {b})")
                with self.subTest(ty=ty):
                    self.variants("\n".join(code), "\n".join(expected) + "\n")

    def test_wrapped_and_constant_operands(self):
        self.variants("""
#from <math> import popcount, lzcnt, tzcnt, mulhi
wrap int8 x = -1
print(popcount(x), lzcnt(x), tzcnt(x), mulhi(x, 127))
print(popcount((wrap int8) -1), lzcnt((uint16) 0), tzcnt((int64) 0))
print(mulhi((int16) -32768, 32767), mulhi((uint64) 4294967296, 4294967296))
""", "8 0 0 -1\n8 16 64\n-16384 1\n")

    def test_select_is_eager_and_ordered(self):
        self.variants("""
mark(int x) { print(x); return x }
x = 0
a = x == 1
print(select(a, mark(3), mark(4)))
print(select(a, false, true))
print(select(!a, -3.5, 4.5))
match select(a, floordiv(1, x), 5) { ok(v) => print(v) panic(e) => print(e) }
match select(!a, 5, floordiv(1, x)) { ok(v) => print(v) panic(e) => print(e) }
""", "3\n4\n4\ntrue\n-3.5\nDivisionByZero\nDivisionByZero\n")

    def test_qualified_intrinsics_and_exact_rounding(self):
        self.variants("""
#import <math> as m
float x = 1.0000001192092896
float y = 0.9999998807907104
float z = -1.0
print(m.fma(x, y, z), x * y + z, m.sqrt(x))
d = 1.0000000000000002
e = 0.9999999999999998
f = -1.0
print(m.fma(d, e, f), d * e + f, m.sqrt(f))
print(m.fma(1.0000000000000002, 0.9999999999999998, -1.0), m.sqrt(4.0))
zero = 0.0
print(m.fma(1.0 / zero, 0.0, 2.0), m.fma(-zero, 1.0, -zero), m.sqrt(-zero))
big = 1.7976931348623157e+308
print(m.fma(big, 2.0, -big))
small = 5e-324
print(m.fma(small, 0.5, small))
""", "-1.4210855e-14 0.0 1.0\n-4.930380657631324e-32 0.0 nan\n"
     "-4.930380657631324e-32 2.0\nnan -0.0 -0.0\n1.7976931348623157e+308\n1e-323\n")

    def test_square_roots(self):
        rng = random.Random(876342)
        for ty, fmt, span in [("float", "f", 120), ("double", "d", 1000)]:
            values = [math.ldexp(rng.random(), rng.randint(-span, span)) for _ in range(96)]
            values = [struct.unpack(fmt, struct.pack(fmt, x))[0] for x in values]
            self.source(f"check({ty} x) {{ print(sqrt(x)) }}\n" + "\n".join(f"check({x})" for x in values))
            result = self.command("run")
            roots = [struct.pack(fmt, float(x)) for x in result.stdout.splitlines()]
            self.assertEqual(roots, [struct.pack(fmt, math.sqrt(x)) for x in values])

    def test_contextual_operand_width(self):
        self.variants("""
#import <math>
float x = math.fma(1.0, 2.0, 0.5)
float y = math.sqrt(4.0)
uint64 z = 18446744073709551615
print(x, y, math.fma(2.0, x, y), mulhi(2, z), select(x < y, 0, z))
""", "2.5 2.0 7.0 1 18446744073709551615\n")

    def test_target_and_lowering(self):
        self.source("""
#import <math>
x = 0
y = 2.0
print(math.popcount(x), math.lzcnt(x), math.tzcnt(x), math.fma(y, y, 1.0), select(x == 0, 1, 4))
""")
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        for level, model in [(1, "qemu64"), (2, "Nehalem"), (3, "max")]:
            with self.subTest(level=level):
                target = f"--target=v{level}"
                listing = self.command("lower", target).stdout
                self.assertIn(b"cmovne", listing)
                self.assertIn(b"popcnt" if level >= 2 else b"scalar bit count", listing)
                self.assertIn(b"vfmadd213sd" if level == 3 else b"software fma", listing)
                self.assertIn(b"lzcnt" if level == 3 else b"bsr", listing)
                self.assertIn(b"tzcnt" if level == 3 else b"bsf", listing)
                self.assertEqual(self.command("run", target).stdout, b"0 32 32 5.0 1\n")
                if emulator:
                    self.command("build", target)
                    result = subprocess.run([emulator, "-cpu", model, self.work / "main"], timeout=10,
                                            capture_output=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, b"0 32 32 5.0 1\n")

    def test_invalid_calls(self):
        for source, diagnostic in [
            ("popcount(1.2)", "integer operands"),
            ("select(1, 2, 3)", "condition requires bool"),
            ('select(true, "a", "b")', "scalar alternatives"),
            ("mulhi(true, false)", "integer operands"),
            ("fma(1, 2)", "requires 3"),
            ("sqrt(1.0, 2.0)", "requires 1"),
            ("lzcnt()", "requires 1"),
            ("int n = popcount(read_line(stdin).len())", "tainted"),
            ("int n = select(read_line(stdin).len() > 0, 1, 2)", "tainted"),
            ("#import <math>\nmath.print(1)", "unknown math member"),
            ("#from <math> import print", "math member"),
        ]:
            with self.subTest(source=source):
                self.reject(source, diagnostic)
