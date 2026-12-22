import math
import operator
import os
import random
import shutil
import struct
import subprocess

from support import CompilerCase


def vector(ty, values):
    return f"{ty}({', '.join(str(x).lower() for x in values)})"


def i32(x):
    return (x + 2**31) % 2**32 - 2**31


def single(x):
    return struct.unpack("f", struct.pack("f", x))[0]


def pairwise(values, cast):
    while len(values) > 1:
        pairs = [cast(x + y) for x, y in zip(values[::2], values[1::2])]
        values = pairs + ([values[-1]] if len(values) % 2 else [])
    return values[0]


class NativeVectors(CompilerCase):
    def variants(self, text, expected):
        self.source(text)
        for target in ["v1", "v2", "v3"]:
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target).stdout.decode(), expected)

    def test_scalar_facts_in_vector_sections(self):
        self.source("""
indices(list(int) xs, int index) {
    v = int4(0,1,2,3)
    print(xs[v.z], xs[v.w])
    v = int4(v.w,v.z,v.y,index)
    return xs[v.w]
}
print(indices([10,20,30,40], 1))
print(indices([10,20,30,40], 4))
""")
        listing = self.command("lower").stdout
        loads = [line for line in listing.splitlines() if b"indexed load" in line]
        self.assertEqual(sum(b"proved OutOfBounds" in line for line in loads), 2)
        self.assertEqual(sum(b"check OutOfBounds" in line for line in loads), 1)
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"30 40\n20\n30 40\n")
        self.assertIn(b"OutOfBounds", result.stderr)

    def test_invalidated_vector_fields(self):
        for mutation in [
            "a = int4(1, 2, 3, 4)",
            "a.w = 4",
            "a = select(a >= 0, 4, a)",
            "a = a + 4",
            "if ok { a = int4(4, 4, 4, 4) }",
            "for i in 1..4 { a = a + 1 }",
        ]:
            self.source(f"""get(list(int) xs, int4 a, bool ok) {{
    if a.w < 0 {{ return 0 }}
    if a.w >= xs.len() {{ return 0 }}
    {mutation}
    return xs[a.w]
}}
print(get([11], int4(1,2,3,0), true))
""")
            with self.subTest(mutation=mutation):
                self.assertIn(b"check OutOfBounds", self.command("lower").stdout)
                self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)

    def test_precheck_tracks_vector_lanes(self):
        for mutation in ["a = int4(1,2,3,4)", "a.w = 4", "a = a + 4"]:
            self.source(f"""get(list(int) xs, int4 a) {{
    precheck (a.w >= 0, a.w < xs.len()) {{
        {mutation}
        return xs[a.w]
    }}
}}
print(get([11], int4(1,2,3,0)))
""")
            for budget in ["0", "1", "10000"]:
                with self.subTest(mutation=mutation, budget=budget):
                    result = self.command("check", "--proof-budget", budget, status=1)
                    self.assertIn(b"precheck at line 2 invalidated", result.stderr)

    def test_mask_count_bounds(self):
        self.source(f"""
xs = {list(range(17))}
ys = {list(range(16))}
v = {vector("float16", list(range(16)))}
i = (v >= 0).sum()
print(xs[i])
print(ys[i])
""")
        listing = self.command("lower").stdout
        self.assertEqual(listing.count(b"proved OutOfBounds"), 1)
        self.assertEqual(listing.count(b"check OutOfBounds"), 1)
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"16\n")
        self.assertIn(b"OutOfBounds", result.stderr)

    def test_reuse_mixed_vector_and_scalar_operands(self):
        source = """
masked(float3 a, int n, float3 b) {
    c = fma(a, a, b)
    m = (c > 0) & (b != 0)
    return n + (m | !m).sum()
}
selected(int4 a, int n, mask4 m, int4 b) {
    int4 c = select(!m, a * n, b)
    return (c + 1).sum() + (c != a).sum()
}
main() {
    print(selected(int4(1,2,3,4), 2, mask4(true,false,true,false), int4(5,6,7,8)))
    print(masked(float3(1,2,3), 3, float3(3,2,1)))
    print(44)
}
"""
        for target in ["--target=v1", "--target=v3"]:
            self.source(source)
            self.assertEqual(self.command("run", target).stdout, b"32\n6\n44\n")
            self.source(source.replace("44", "45"))
            result = self.command("run", target, "--timings")
            self.assertIn(b"checked 2   encoded 2", result.stderr)
            self.assertEqual(result.stdout, b"32\n6\n45\n")

    def test_wrapping_and_comparison(self):
        rng = random.Random(18793)
        for lanes in [2, 3, 4]:
            ty = f"int{lanes}"
            mask = f"mask{lanes}"
            ops = {"+": operator.add, "-": operator.sub, "*": operator.mul, "^": operator.xor,
                   "&": operator.and_, "|": operator.or_}
            predicates = {"<": operator.lt, "<=": operator.le, ">": operator.gt, ">=": operator.ge,
                          "==": operator.eq, "!=": operator.ne}
            body = [f"check({ty} a, {ty} b) {{"]
            for op in [*ops, *predicates]:
                body.append(f"print(a {op} b)")
            body.extend(["print(a.dot(b), a.sum(), b.sum())", "print(select(a < b, a, b))", "}"])
            expected = []
            edges = [0, -1, 1, -2**31, 2**31 - 1]
            for trial in range(35):
                a = [rng.choice(edges) if trial < 10 else rng.randint(-2**31, 2**31 - 1) for _ in range(lanes)]
                b = [rng.choice(edges) if trial < 10 else rng.randint(-2**31, 2**31 - 1) for _ in range(lanes)]
                body.append(f"check({vector(ty, a)}, {vector(ty, b)})")
                for op in ops.values():
                    expected.append(vector(ty, [i32(op(x, y)) for x, y in zip(a, b)]))
                for op in predicates.values():
                    expected.append(vector(mask, [op(x, y) for x, y in zip(a, b)]))
                dot = i32(sum(x * y for x, y in zip(a, b)))
                expected.append(f"{dot} {i32(sum(a))} {i32(sum(b))}")
                expected.append(vector(ty, [min(x, y) for x, y in zip(a, b)]))
            with self.subTest(ty=ty):
                self.variants("\n".join(body), "\n".join(expected) + "\n")

    def test_fixed_reduction_tree(self):
        rng = random.Random(192846)
        for base, lanes in [("float", 2), ("float", 3), ("float", 4), ("float", 8), ("float", 16),
                            ("double", 2), ("double", 3), ("double", 4), ("double", 8)]:
            ty = f"{base}{lanes}"
            cast = single if base == "float" else float
            fmt = "f" if base == "float" else "d"
            program = [f"check({ty} a, {ty} b) {{ print(a.sum(), a.dot(b), (a * b + a).sum()) }}"]
            expected = []
            for trial in range(40):
                a = [cast(rng.uniform(-1e9, 1e9)) for _ in range(lanes)]
                b = [cast(rng.uniform(-1e5, 1e5)) for _ in range(lanes)]
                if not trial:
                    a = [cast(x) for x in ([1e30, 1.0, -1e30, 1.0] * 4)[:lanes]]
                program.append(f"check({vector(ty, a)}, {vector(ty, b)})")
                product = [cast(x * y) for x, y in zip(a, b)]
                added = [cast(x + y) for x, y in zip(a, product)]
                expected.extend(struct.pack(fmt, pairwise(v, cast)) for v in [a, product, added])
            self.source("\n".join(program))
            answers = []
            for target in ["v1", "v2", "v3"]:
                with self.subTest(ty=ty, target=target):
                    output = self.command("run", "--target=" + target).stdout
                    answers.append(output)
                    self.assertEqual([struct.pack(fmt, float(x)) for x in output.split()], expected)
            self.assertEqual(len(set(answers)), 1)

    def test_masks_and_lanes(self):
        self.variants("""
struct Pair { float4 left; float4 right }
join(Pair p) { return p.left + p.right }
count(mask8 v) { return v.sum() }
v = float4(w = 4, z = 3, x = 1, y = 2)
w = v
v.y += 7
pair = Pair(v, w)
print(v, w, join(pair), pair.left.y)
m = mask8(true,false,true,false,true,true,false,true)
print(count(m), m.any(), m.all(), m.sum(), !m)
print((m | !m).all(), (m & !m).any(), (m ^ !m).sum())
print(select(m, float8(1,2,3,4,5,6,7,8), 0.0))
print(select(true, w, v))
print((mask3(true, true, false) == mask3(true, false, false)).sum())
print(sizeof(float2), sizeof(int4), sizeof(double4), sizeof(float8))
""", "float4(1.0, 9.0, 3.0, 4.0) float4(1.0, 2.0, 3.0, 4.0) float4(2.0, 11.0, 6.0, 8.0) 9.0\n"
     "5 true false 5 mask8(false, true, false, true, false, false, true, false)\ntrue false 8\n"
     "float8(1.0, 0.0, 3.0, 0.0, 5.0, 6.0, 0.0, 8.0)\nfloat4(1.0, 2.0, 3.0, 4.0)\n2\n8 16 32 32\n")

    def test_explicit_fma_and_square_root(self):
        self.variants("""
double4 exact(double4 a, double4 b, double4 c) { return fma(a, b, c) }
x = double4(1.0000000000000002, 0.0, 5e-324, 1.7976931348623157e308)
y = double4(0.9999999999999998, -1.0, 0.5, 2.0)
z = double4(-1.0, -0.0, 5e-324, -1.7976931348623157e308)
print(exact(x, y, z))
print(x * y + z)
a = float8(1, 2, 3, 4, -5, -6, -7, -8)
print(sqrt(a * a).sum(), fma(a, -2.0, a).sum())
print(4.0 - float3(1,2,3), 6.0 / float2(2,3))
print(-double3(0.0, -0.0, 2.0))
""", "double4(-4.930380657631324e-32, -0.0, 1e-323, 1.7976931348623157e+308)\n"
     "double4(0.0, -0.0, 5e-324, inf)\n36.0 16.0\nfloat3(3.0, 2.0, 1.0) float2(3.0, 2.0)\n"
     "double3(-0.0, 0.0, -2.0)\n")

    def test_unordered_comparisons(self):
        values = [math.nan, math.inf, -math.inf, -0.0]
        ops = {"<": operator.lt, "<=": operator.le, ">": operator.gt, ">=": operator.ge,
               "==": operator.eq, "!=": operator.ne}
        for name in ["float", "double"]:
            ty = name + "4"
            program = [f"{name} z = 0.0", f"{name} one = 1.0", f"v = {ty}(z / z, one / z, -one / z, -z)"]
            expected = []
            for op, compare in ops.items():
                program.append(f"print(v {op} 0.0, 0.0 {op} v)")
                expected.append(vector("mask4", [compare(x, 0.0) for x in values]) + " " +
                                vector("mask4", [compare(0.0, x) for x in values]))
            program.append("print(select(v >= 0.0, v, -1.0))")
            expected.append(f"{ty}(-1.0, inf, -1.0, -0.0)")
            self.variants("\n".join(program), "\n".join(expected) + "\n")

    def test_integer_lane_failures(self):
        self.variants("""
x = int4(-2147483648, -3, 3, 8)
print(floordiv(x, -1), x % 2, x >> 1)
print(x / 2)
match floordiv(x, int4(1, 1, 0, 1)) { panic(e) => print(e) }
print(x << int4(1, 1, -1, 1))
""", "int4(-2147483648, 3, -3, -8) int4(0, 1, 1, 0) int4(-1073741824, -2, 1, 4)\n"
     "double4(-1073741824.0, -1.5, 1.5, 4.0)\nDivisionByZero\nint4(0, -6, -2147483648, 16)\n")

    def test_spills_and_nested_calls(self):
        code = ["twice(float4 v) { return 2 * v }"]
        for i in range(24):
            code.append(f"v{i} = float4({i}, 1, 2, 3)")
        code.append("for i in 1..9 { v0 = twice(v0) + v1 }")
        code.append("print((" + " + ".join(f"v{i}" for i in range(24)) + ").sum())")
        result = 6 * 512 + 7 * 511 + sum(range(1, 24)) + 6 * 23
        self.variants("\n".join(code), f"{result}.0\n")

    def test_wide_live_ranges_and_branches(self):
        self.variants("""
kernel(int n, bool early) {
    x = float8(1,2,3,4,5,6,7,8)
    y = x * 2
    step = float8(2,1,4,3,6,5,8,7)
    for i in 1..n {
        x += step
        if i % 2 == 0 { y = y + x }
        if early && i == 3 { return (x + y).sum() }
        y = y + 1
    }
    return (x + y).sum()
}
print(kernel(9, false), kernel(9, true), kernel(-1, false))
""", "1368.0 340.0 108.0\n")

    def test_wide_spills_across_helpers_and_catches(self):
        self.variants("""
inc(float8 v) { return v + 1 }
list(float) values = []
x = float8(1,2,3,4,5,6,7,8)
for i in 1..5 {
    x = inc(x)
    if i == 2 { values.append(x.sum()) }
    match floordiv(4, i - 3) { panic(e) => print(e, x.sum()) }
    values.append(x.sum())
}
print(values, x.sum())
""", "DivisionByZero 60.0\n[44.0, 52.0, 52.0, 60.0, 68.0, 76.0] 76.0\n")

    def test_three_lane_padding_and_register_reuse(self):
        self.variants("""
step(double3 x, double3 y) {
    a = x + 2.0
    b = y * 3.0
    for i in 1..3 {
        a = b - a
        b = select(a > 0.0, a, b)
    }
    return (a + b).sum()
}
print(step(double3(1,2,3), double3(5,6,7)))
""", "84.0\n")

    def test_isa_lowering(self):
        self.source("""
x = float8(1,2,3,4,5,6,7,8)
print((x * x + x).sum(), (int4(1,2,3,4) * 2).sum())
""")
        old = self.command("lower", "--target=v1").stdout
        new = self.command("lower").stdout
        self.assertIn(b"2 x mulps", old)
        self.assertIn(b"pmuludq", old)
        self.assertIn(b"vmulps", new)
        self.assertIn(b"vpmulld", new)
        self.assertIn(b"fixed tree", new)
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            return
        for level, models in [(1, ["qemu64"]), (2, ["Nehalem"]), (3, ["max", "max,-avx2"])]:
            self.command("build", f"--target=v{level}")
            for model in models:
                with self.subTest(level=level, model=model):
                    result = subprocess.run([emulator, "-cpu", model, self.work / "main"], timeout=10,
                                            capture_output=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, b"240.0 20\n")
        self.source("m = mask8(true,false,true,false,true,false,true,false)\nprint((!m).sum())")
        self.command("build")
        result = subprocess.run([emulator, "-cpu", "max,-avx2", self.work / "main"], timeout=10,
                                capture_output=True)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b"UnsupportedCpu", result.stderr)

    def test_vector_errors(self):
        for code, message in [
            ("v = float4(1, 2, 3)", "requires 4 lanes"),
            ("v = int2(1, 2, 3)", "extra or duplicate"),
            ("v = float2(z=1, x=3)", "invalid lane"),
            ("print(float2(1,2).z)", "no field"),
            ("print(float8(1,2,3,4,5,6,7,8).x)", "no field"),
            ("print(float2(1,2) + int2(3,4))", "incompatible vector types"),
            ("if float2(1, 2) < 3.0 { print(0) }", "condition requires bool"),
            ("print(int2(1,2) < 2 < 3)", "cannot be chained"),
            ("print(select(mask2(true,false), int3(1,2,3), int3(4,5,6)))", "incompatible vector types"),
            ("print(int2(1,2).any())", "unknown method"),
            ("print(mask2(true,false) + mask2(false,true))", "not defined"),
            ("print(sqrt(int2(1,2)))", "not defined"),
            ("float4 x = 2.0", "cannot convert"),
            ("int n = int2(read_line(stdin).len(), 1).sum()", "tainted"),
        ]:
            with self.subTest(code=code):
                self.reject(code, message)
