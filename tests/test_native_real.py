import math
import random
import struct

from test_native_abi import body
from test_native_zmm import WideVectorChecks


def narrowed(x, fmt):
    return struct.unpack(fmt, struct.pack(fmt, x))[0]


class ScalarRegisters(WideVectorChecks):
    def listing(self, target="v1"):
        code = self.command("build", "--asm", "--target=" + target).stdout.decode()
        image = (self.work / "main").read_bytes()
        self.assertEqual(struct.unpack_from("<H", image, 56)[0], 2)
        return code

    def test_four_register_dot_without_contraction_or_spills(self):
        for ty, suffix in (("float", "ss"), ("double", "sd")):
            with self.subTest(ty=ty):
                self.output(f"""dot4({ty} a, {ty} b, {ty} c, {ty} d) {{ return a*b+c*d }}
print(dot4(1.5,2.0,9.5,-2.5))
""", "-20.75\n")
                for level in ("v1", "v3"):
                    instructions = body(self.listing(level), "dot4")
                    self.assertNotRegex(instructions, r"cvt|movq|rsp|rbx|fmadd|call")
                    self.assertEqual(instructions.count("mul" + suffix), 2)
                    self.assertEqual(instructions.count("add" + suffix), 1)

    def test_incoming_registers_and_overflow_arguments(self):
        rng = random.Random(1940)
        for count in (6, 7, 8, 9, 11, 19, 32):
            for ty, fmt in (("float", "f"), ("double", "d")):
                with self.subTest(ty=ty, count=count):
                    params = ", ".join(f"{ty} x{j}" for j in range(count))
                    terms = " + ".join(f"x{j} * {j + 1}" for j in range(count))
                    lines = [f"weighted({params}) {{ return {terms} }}"]
                    expected = []
                    for _ in range(6):
                        args = [narrowed(rng.uniform(-10, 10), fmt) for j in range(count)]
                        lines.append(f"print(weighted({', '.join(map(str, args))}))")
                        total = 0
                        for j, a in enumerate(args):
                            total = narrowed(total + narrowed((j + 1) * a, fmt), fmt)
                        expected.append(total)
                    self.source("\n".join(lines))
                    out = self.command("run").stdout.splitlines()
                    self.assertEqual([narrowed(float(x), fmt) for x in out], expected)
                    self.assertIn("xmm", body(self.listing(), "weighted"))

    def test_overlapping_operands_and_live_ranges(self):
        rng = random.Random(8087)
        for ty, fmt in (("float", "f"), ("double", "d")):
            with self.subTest(ty=ty):
                lines = [f"update({ty} a, {ty} b, {ty} c, {ty} d, {ty} e, int n) {{",
                         "for i in 1..n {", "b = a - b", "c = b + c", "a = d / (c*c+1)",
                         "if a > b { d = a+b } else { d = a-b }",
                         "e = e + d", "}", "return a+b+c+d+e", "}"]
                expected = []
                for _ in range(11):
                    args = [narrowed(rng.uniform(-1, 1), fmt) for j in range(5)]
                    n = rng.randrange(1, 20)
                    lines.append(f"print(update({', '.join(map(str, args))}, {n}))")
                    a, b, c, d, e = args
                    for _ in range(n):
                        b = narrowed(a-b, fmt)
                        c = narrowed(b+c, fmt)
                        a = narrowed(d / narrowed(narrowed(c*c, fmt)+1, fmt), fmt)
                        d = narrowed(a+b if a > b else a-b, fmt)
                        e = narrowed(e+d, fmt)
                    total = a
                    for x in (b, c, d, e):
                        total = narrowed(total+x, fmt)
                    expected.append(total)
                source = "\n".join(lines)
                self.source(source)
                before = self.command("run").stdout
                self.assertEqual([narrowed(float(x), fmt) for x in before.splitlines()], expected)
                self.assertIn("xmm", body(self.listing(), "update"))
                self.source(source + "\nprint([1])")
                self.assertEqual(self.command("run").stdout, before + b"[1]\n")

    def test_fma_sqrt_rounding_and_zero(self):
        source = """strict(float a, float b, float c) { return a*b+c }
fused(float a, float b, float c) { return fma(a, b, c) }
root(float a) { return sqrt(a) }
print(strict(1.0000001192092896, 0.9999998807907104, -1.0))
print(fused(1.0000001192092896, 0.9999998807907104, -1.0))
print(fused(-0.0, 1, -0.0), root(-0.0), root(-1.0))
"""
        expected = "0.0\n-1.4210855e-14\n-0.0 -0.0 nan\n"
        self.output(source, expected)
        code = self.listing("v3")
        self.assertIn("vfmadd213ss", body(code, "fused"))
        self.assertIn("sqrtss", body(code, "root"))
        self.assertNotIn("fmadd", body(code, "strict"))
        self.assertEqual(self.command("run", "--target=v1").stdout.decode(), expected)

    def test_legacy_vex_evex_ordering_and_nan(self):
        for ty, suffix in (("float", "ss"), ("double", "sd")):
            source = f"""
le({ty} a, {ty} b) {{ REGION {{ return a <= b }} }}
gt({ty} a, {ty} b) {{ REGION {{ return a > b }} }}
ne({ty} a, {ty} b) {{ REGION {{ return a != b }} }}
arg({ty} a, {ty} b) {{ REGION {{ return a / b }} }}
"""
            expected = []
            for x, y in ((1.0, 2.0), (2.0, 1.0), (-0.0, 0.0), (math.nan, 1.0), (2.0, math.nan)):
                a = "arg(0, 0)" if math.isnan(x) else str(x)
                b = "arg(0, 0)" if math.isnan(y) else str(y)
                source += f"print(le({a}, {b}), gt({a}, {b}), ne({a}, {b}))\n"
                expected.append(f"{x <= y} {x > y} {x != y}".lower())
            output = "\n".join(expected) + "\n"
            for level, region in (("v1", "encoding(short)"), ("v3", "encoding(vex)"), ("v4", "encoding(evex)")):
                with self.subTest(ty=ty, region=region):
                    self.source(source.replace("REGION", region))
                    listing = self.listing(level)
                    self.assertIn("cmp" + suffix, body(listing, "le"))
                    if level == "v4":
                        self.run_v4(output)
                    else:
                        self.assertEqual(self.command("run", "--target=" + level).stdout.decode(), output)

    def test_mixed_representation_reentry(self):
        source = """mix(float a, float b, double c) {
    x = a + b
    y = (double)x + c
    m = select(x > 0, x, -x)
    return y * (double)m
}
print(mix(1.5, -5.0, 3.0), mix(10.0, -2.0, -4.0))
"""
        self.output(source, "-1.75 32.0\n")
        cold = self.listing()
        self.assertEqual(self.listing(), cold)
        self.output(source + "\nprint([1])", "-1.75 32.0\n[1]\n")
        self.source(source)
        self.assertEqual(self.listing(), cold)
