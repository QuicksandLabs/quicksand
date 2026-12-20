import math
import operator
import os
import random
import re
import shlex
import shutil
import subprocess

from support import CompilerCase
from test_native_vectors import vector


X = "float16(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16)"
Y = "double8(1,2,3,4,5,6,7,8)"
OPERATIONS = f"""
kernel(float16 a, double8 b) {{
    c = a * a + 1
    d = b * b - 4
    ma = a > 6.0
    mb = b < 3.0
    print(a.sum(), b.sum(), c.dot(a), d.dot(b))
    print(ma.sum(), mb.sum(), ma.all(), mb.any(), (!ma).sum(), (ma ^ !ma).all())
    print(select(ma, -c, c).sum(), select(mb, -d, d).sum())
    print(fma(a, c, -c).sum(), sqrt(b * b).sum(), (d / 2).sum(), fma(b, d, d).sum())
}}
print(sizeof(float16), sizeof(double8), sizeof(mask16), sizeof(int16))
kernel({X}, {Y})
"""
RESULT = ("64 64 64 2\n136.0 36.0 18632.0 1152.0\n10 2 false true 6 true\n"
          "-1318.0 178.0\n17120.0 36.0 86.0 1324.0\n")
CACHED = f"""
square(float16 x) {{ return fma(x, x, x) }}
first(float16 x) {{ float16 y = square(x); return y.sum() }}
second(double8 y) {{ return select(y > 4, y, -y).sum() }}
main() {{
    x = {X}
    y = {Y}
    print(first(x), second(y), 42)
}}
"""


class WideVectorChecks(CompilerCase):
    def run_v4(self, expected):
        image = self.work / "main"
        runner = os.environ.get("QS_AVX512_RUNNER")
        if not runner and b"Host x86-64-v4" not in self.command("hints", "cpu", "--target=v4").stdout:
            return
        command = shlex.split(runner) if runner else []
        result = subprocess.run([*command, image], capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.decode(), expected)
        self.assertNotIn(b"storage imbalance", result.stderr)

    def compare_evex(self, assembly):
        if not shutil.which("as") or not shutil.which("objcopy"):
            self.skipTest("GNU assembler and objcopy are required")
        lines = [m.groups() for line in assembly.decode().splitlines()
                 if (m := re.fullmatch(r"[a-f0-9]+ +(62[a-f0-9]+) +(v.+)", line)) and "[" not in line]
        self.assertGreater(len(lines), 40)
        instructions = ".intel_syntax noprefix\n.text\n" + "\n".join("{evex} " + x[1] for x in lines) + "\n"
        source = self.work / "program.s"
        obj = self.work / "program.o"
        raw = self.work / "program.bin"
        source.write_text(instructions)
        subprocess.run(["as", "--64", "-o", obj, source], check=True, capture_output=True, timeout=10)
        subprocess.run(["objcopy", "-O", "binary", "-j", ".text", obj, raw], check=True, timeout=10)
        self.assertEqual(raw.read_bytes(), bytes.fromhex("".join(x[0] for x in lines)))


class WideVectors(WideVectorChecks):
    def check_variants(self, source, expected):
        self.source(source)
        for mode in ("v1", "v2", "v3"):
            with self.subTest(target=mode):
                self.assertEqual(self.command("run", "--target=" + mode).stdout.decode(), expected)
        self.command("build", "--target=v4", "--asm")
        self.run_v4(expected)

    def test_arithmetic_and_instruction_sets(self):
        self.check_variants(OPERATIONS, RESULT)
        for target, variant in [("v1", "4 x mulps"), ("v2", "4 x mulps"),
                                ("v3", "2 x vmulps"), ("v4", "vmulps zmm")]:
            self.assertIn(variant.encode(), self.command("lower", "--target=" + target).stdout)
        for args in ((), ("--target=v1",), ("--target=v2",), ("--target=v3",)):
            asm = self.command("build", "--asm", *args).stdout
            self.assertNotIn(b"zmm", asm)
            if not args:
                self.assertIn(b"vmulps ymm", asm)
        code = self.command("build", "--asm", "--target=v4").stdout
        for instruction in [b"vaddps zmm", b"vsubpd zmm", b"vextractf32x4", b"vinsertf32x4",
                            b"vfmadd213ps zmm", b"vfmadd213pd zmm", b"vpmovsxdq zmm",
                            b"vcmpps k1", b"vcmppd k1", b"vpternlogd zmm", b"vsqrtpd zmm",
                            b"vdivpd zmm", b"vzeroupper", b"xgetbv"]:
            self.assertIn(instruction, code)
        guards = self.command("hints", "cpu", "--target=v4").stdout.split(b"Required extensions")[-1]
        self.assertIn(b"AVX-512F", guards)
        self.assertNotIn(b"AVX-512BW", guards)
        self.assertNotIn(b"   FMA", guards)
        emulator = os.getenv("QS_QEMU") or shutil.which("qemu-x86_64")
        if emulator:
            for cpu in ["qemu64", "max,-xsave", "max,-avx", "max,-avx512f"]:
                result = subprocess.run([emulator, "-cpu", cpu, self.work / "main"],
                                        capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(result.stdout, b"")
                self.assertIn(b"UnsupportedCpu", result.stderr)

    def test_register_encodings_against_assembler(self):
        self.source(OPERATIONS)
        self.compare_evex(self.command("build", "--asm", "--target=v4").stdout)

    def test_cached_wide_values_and_fragments(self):
        for profile in ["v1", "v2", "v3", "v4"]:
            target = "--target=" + profile
            with self.subTest(target=target):
                self.source(CACHED)
                self.command("build", target, "-j1")
                self.source(CACHED.replace("42", "43"))
                hot = self.command("build", target, "-j4", "--timings", "--asm")
                self.assertIn(b"reused syntax 3   checked 3   encoded 3", hot.stderr)
                cold = self.command("build", target, "--no-cache", "--asm", "-o", "fresh")
                self.assertEqual(hot.stdout, cold.stdout)
                image = self.work / "main"
                self.assertEqual(image.read_bytes(), (self.work / "fresh").read_bytes())
                expected = "1632.0 16.0 43\n"
                if profile == "v4":
                    self.run_v4(expected)
                else:
                    self.assertEqual(subprocess.check_output([image], timeout=5), expected.encode())

    def test_relocated_query_traces(self):
        self.source(CACHED)
        sql = "select type, source(span) as code from exprs"
        self.command("query", "--format", "json", sql)
        self.source("\n\n" + CACHED.replace("42", "41").replace("x, x, x", "x,  x,    x"))
        update = self.command("query", "--format", "json", "--timings", sql)
        self.assertIn(b"reused syntax 3   checked 3", update.stderr)
        for value in (b"float16", b"double8", b"mask8", b"fma(x,  x,    x)"):
            self.assertIn(value, update.stdout)
        for table in ["functions", "instances", "exprs", "refs", "flows", "checks", "calls"]:
            query = f"select *,source(span) as code from {table}"
            hot = self.command("query", "--format", "json", "--no-update", query)
            cold = self.command("query", "--format", "json", "--no-cache", query)
            self.assertEqual(hot.stdout, cold.stdout, table)

    def test_input_proofs_are_recomputed_after_a_cache_hit(self):
        source = f"""
compute(int n) {{
    if n < 0 {{ print(({X} * 2).sum()) }}
    return n
}}
main() {{ print(compute(1)) }}
"""
        for n in [1, -1, 2, -3]:
            self.source(source.replace("compute(1)", f"compute({n})"))
            built = self.command("build", "--target=v4", "--timings")
            if n != 1:
                self.assertIn(b"reused syntax 1   checked 1   encoded 0", built.stderr)
            self.command("build", "--target=v4", "--no-cache", "-o", "fresh")
            data = (self.work / "main").read_bytes()
            self.assertEqual(data, (self.work / "fresh").read_bytes())
            self.assertEqual(b"UnsupportedCpu" in data, n < 0)
            if n > 0:
                self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), f"{n}\n".encode())
            else:
                self.run_v4(f"272.0\n{n}\n")

    def test_mask_arithmetic(self):
        rng = random.Random(24127)
        choices = [0, 1, 15, 0x8000, 0xff00, 0xaaaa, 0xffff]
        choices.extend(rng.randrange(65536) for _ in range(22))
        code = ["""
evaluate(mask16 a, mask16 b) {
    print(a.sum(), a.all(), a.any(), (!a).sum())
    print((a == b).sum(), (a != b).sum(), (a ^ b).sum())
    print((a | b).sum(), (a & b).sum(), select(a, b, !b).sum())
}
"""]
        expected = []
        for x, y in zip(choices, reversed(choices)):
            a, b = (vector("mask16", [bool(k & (1 << j)) for j in range(16)]) for k in (x, y))
            code.append(f"evaluate({a}, {b})")
            different = (x ^ y).bit_count()
            expected.append(f"{x.bit_count()} {x == 65535} {x != 0} {16 - x.bit_count()}".lower())
            expected.append(f"{16 - different} {different} {different}")
            expected.append(f"{(x | y).bit_count()} {(x & y).bit_count()} {16 - different}")
        self.check_variants("\n".join(code), "\n".join(expected) + "\n")

    def test_unordered_and_signed_zero(self):
        for name, lanes in [("float", 16), ("double", 8)]:
            ty = name + str(lanes)
            source = [f"{name} z = 0.0", f"{name} one = 1.0",
                      "x = " + vector(ty, ["z / z", "one / z", "-one / z", "-z"] * (lanes // 4))]
            values = [math.nan, math.inf, -math.inf, -0.0] * (lanes // 4)
            expected = []
            for op, compare in [("==", operator.eq), ("!=", operator.ne), ("<", operator.lt),
                                ("<=", operator.le), (">", operator.gt), (">=", operator.ge)]:
                source.append(f"print(x {op} 0.0, 0.0 {op} x)")
                expected.append(vector(f"mask{lanes}", [compare(v, 0) for v in values]) + " " +
                                vector(f"mask{lanes}", [compare(0, v) for v in values]))
            source.append("print(select(x >= 0.0, x, -1.0))")
            expected.append(vector(ty, [-1.0, math.inf, -1.0, -0.0] * (lanes // 4)))
            with self.subTest(vector=ty):
                self.check_variants("\n".join(source), "\n".join(expected) + "\n")

    def test_fixed_reduction_tree(self):
        for ty, lanes in [("float16", 16), ("double8", 8)]:
            scale = 1e30 if lanes == 16 else 1e200
            inputs = [scale, 1.0, -scale, 1.0, 5, 7, 9, -3] * (lanes // 8)
            v = vector(ty, inputs)
            result = 18.0 * (lanes // 8)
            self.check_variants(f"x = {v}\nprint(x.sum(), x.dot(x - x + 2))", f"{result} {result * 2}\n")

    def test_packed_reductions_preserve_pair_order(self):
        source = f"""
fold(float16 x, double8 y, int n) {{
    a = x
    b = y
    float first = 0.0
    double second = 0.0
    int count = 0
    for i in 1..n {{
        first += (a * a).sum()
        second += (b * b).sum()
        count += (a > 7).sum()
    }}
    print(first, second, count)
}}
fold({X}, {Y}, 31)
"""
        self.check_variants(source, "46376.0 6324.0 279\n")
        for level, needles in [
            ("v3", ["vshufps ymm", "vshufpd ymm", "vmovmskps", "vextractf128", "vaddss", "vaddsd"]),
            ("v4", ["vshufps zmm", "vshufpd zmm", "vshuff32x4", "vptestmd", "kmovw", "vaddss", "vaddsd"])
        ]:
            with self.subTest(level=level):
                asm = self.command("build", "--asm", "--target=" + level).stdout.decode()
                for name in needles:
                    self.assertIn(name, asm)
                listing = self.command("lower", "--target=" + level).stdout.decode()
                self.assertIn("fixed tree sum, vshufps", listing)
                self.assertIn("fixed tree sum, vshufpd", listing)
                self.assertIn("vptestmd, kmovw" if level == "v4" else "2 x vmovmskps", listing)

    def test_scalar_rounding_and_casts_after_ymm(self):
        source = """
mix(float8 y, float z, list(float) xs, uint64 big) {
    saved0 int i = 0
    v = (y*y).sum()
    a = (double)big
    b = (uint64) a
    c = (uint64) (a - 4096.0)
    result = fma(v, z, z)
    h = sqrt(z)
    t = xs[i] + h
    check = result > v
    print(v, b, c, result, t, check)
}
mix(float8(1,2,3,4,5,6,7,8), 4, [5.0], 9223372036854779904)
match mix(float8(1,2,3,4,5,6,7,8), 4, [5.0], 18446744073709551615) { panic(e) => print(e) }
"""
        expected = "204.0 9223372036854779904 9223372036854775808 820.0 7.0 true\nCastOutOfRange\n"
        self.check_variants(source, expected)
        asm = self.command("build", "--asm", "--target=v3").stdout
        for name in [b"vfmadd213ss", b"vsqrtss", b"vcvttsd2si", b"vucomisd", b"vcvtss2sd"]:
            self.assertIn(name, asm)

    def test_double_select_reuses_live_upper_lanes(self):
        self.check_variants("""
merge(double8 a, double8 b, int n) {
    x = a
    y = b
    for i in 1..n {
        x = select(x < y, x, y)
        y = select(y > x, y, x)
    }
    return x.sum() + y.sum()
}
print(merge(double8(1,2,3,4,5,6,7,8), double8(8,7,6,5,4,3,2,1), 5))
""", "56.0\n")

    def test_spills_pins_and_returns(self):
        self.check_variants(f"""
noinline step(float16 x, double8 y, mask16 m) {{
    return select(m, x, -x) + 1, y * 2
}}
compute(int n) {{
    saved0 int limit = n
    saved1 int offset = 8
    x = {X}
    y = {Y}
    m = x > 8
    for i in 1..limit {{
        x, y = step(x, y, m)
        match floordiv(12, offset - i) {{ panic(e) => print(e, x.sum(), y.sum()) }}
    }}
    return x.sum(), y.sum()
}}
a,b = compute(10)
print(a,b)
""", "DivisionByZero 200.0 9216.0\n216.0 36864.0\n")

    def test_unguarded_inactive_operations(self):
        self.source(f"""
unreachable() {{ print(({X} * 2).sum()) }}
cold(int n) {{
    if n < 0 {{ unreachable() }}
    if n == 0 {{ print(({Y} * 8).sum()) }}
    return n
}}
if false {{ print(({X} * 3).sum()) }}
print(cold(1))
""")
        self.assertEqual(self.command("run", "--target=v4").stdout, b"1\n")
        self.command("build", "--target=v4")
        image = (self.work / "main").read_bytes()
        self.assertFalse(b"UnsupportedCpu" in image)

    def test_complete_guard(self):
        self.source(f"""
work(int n, float16 x, float8 y) {{
    m = y > 2.0
    print(popcount(n), lzcnt(n), tzcnt(n), (!m & !m).sum())
    print(fma(y, y, -y).sum(), fma(x, x, -x).sum())
}}
work(12, {X}, float8(1,2,3,4,5,6,7,8))
""")
        self.command("build", "--target=v4", "--asm")
        self.run_v4("2 28 2 2\n168.0 1360.0\n")
        required = self.command("hints", "cpu", "--target=v4").stdout.split(b"Required extensions")[-1]
        for feature in (b"POPCNT", b"LZCNT", b"BMI1", b"FMA", b"AVX2", b"AVX-512F"):
            self.assertIn(feature, required)

    def test_runtime_fallback_needs_no_fixed_guard(self):
        self.source(f"""
evaluate(float16 x) {{ print(target.vector.bytes, (x * x).sum()) }}
dispatch(v4, v3, default) {{ evaluate({X}) }}
dispatch(avx512f, default) {{ evaluate({X}) }}
""")
        self.command("build", "--asm")
        self.run_v4("64 1496.0\n64 1496.0\n")
        image = self.work / "main"
        self.assertFalse(b"UnsupportedCpu" in image.read_bytes())
        emulator = os.getenv("QS_QEMU") or shutil.which("qemu-x86_64")
        if emulator:
            for model, width in (("qemu64", 16), ("max,-avx512f", 32), ("max,-avx2,-avx512f", 16)):
                result = subprocess.run([emulator, "-cpu", model, image], capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout.decode(), f"{width} 1496.0\n16 1496.0\n")

    def test_in_place_accumulators_and_aliases(self):
        code = ["compute(float16 x, int n) {"]
        for j in range(12):
            code.append(f"a{j} = x + {j + 1}")
        code.extend(["for i in 1..n {", "    m = a0 > 10"])
        for j in range(12):
            code.append(f"    a{j} = fma(a{j}, x - x + 1, select(m, x, -x))")
        code.append("}")
        code.append("return " + " + ".join(f"a{j}.sum()" for j in range(12)))
        code.extend(["}", f"print(compute({X}, 41))"])
        sums = 0
        for x in range(1, 17):
            for j in range(12):
                sums += x + j + 1 + 41 * (x if x + 1 > 10 else -x)
        self.check_variants("\n".join(code), f"{sums}.0\n")

    def test_dispatch_and_target_ceilings(self):
        source = f"""
compute(float16 x) {{ return fma(x, x, -x).sum() }}
leaf(float16 x) target(v4, v3, v2, default) {{ return compute(x) }}
x = {X}
print(leaf(x))
dispatch(v4, v3, v2, default) {{ print(compute(x)) }}
dispatch(avx512f, default) {{ print(compute(x)) }}
dispatch(v4, v3, default, prefer(256)) {{ print(compute(x)) }}
apply (cpu = cpu.limit(v2)) {{ dispatch(v4, default) {{ print(compute(x)) }} }}
"""
        expected = "1360.0\n" * 5
        self.output(source, expected)
        code = self.command("build", "--asm").stdout
        self.assertIn(b"vfmadd213ps zmm", code)
        self.assertIn(b"vfmadd213ps ymm", code)
        self.run_v4(expected)
        narrowed = self.command("build", "--asm", "--target=v3").stdout
        self.assertNotIn(b"zmm", narrowed)

    def test_explicit_lane_diagnostics(self):
        for code, message in [
            ("print(float16(1,2,3,4,5,6,7,8))", "requires 16 lanes"),
            ("print(double8(1,2,3,4))", "requires 8 lanes"),
            ("print(mask16(true))", "requires 16 lanes"),
            (f"print({X} + {Y})", "incompatible vector types"),
            (f"print({X}.x)", "no field"),
            (f"print(select({Y} > 0, {X}, {X}))", "incompatible vector types"),
        ]:
            with self.subTest(code=code):
                self.reject(code, message)
