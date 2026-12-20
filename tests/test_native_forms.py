import random
import re
import subprocess

from support import CompilerCase


class InstructionSelection(CompilerCase):
    def exercise(self, width, signed, wrapped):
        kind = f"{'' if signed else 'u'}int{width}"
        ty = f"wrap {kind}" if wrapped else kind
        size = 1 << width
        low = -size // 2 if signed else 0
        high = size + low - 1
        factors = [("lea", k) for k in (2, 3, 4, 5, 8, 9)]
        factors.extend(("shift", 1 << k) for k in [1, 2, 3, width // 2, width - 1 - signed])
        sums = [1, 15, high] + ([-1, -14, low] if signed else [])
        expressions = [f"isel({form}) x * {k}" for form, k in factors]
        expressions += [f"isel(lea) x + {k}" for k in sums]
        expressions += ["isel(lea) x + y", "isel(lea) 5 * x", "isel(shift) 4 * x"]
        source = [f"apply_ops({ty} x, {ty} y) {{"]
        for e in expressions:
            source.append(f"print({e})" if wrapped else f"match {e} {{ ok(v) => print(v) panic(e) => print(e) }}")
        source.append("}")
        points = {0, 1, high, low, high - 1, low + 1}
        for _, k in factors:
            for limit in [high // k, -(-low // k)]:
                points.update(x for x in range(limit - 1, limit + 2) if low <= x <= high)
        for k in sums:
            points.update(x for x in (high - k, high - k + 1, low - k - 1, low - k) if low <= x <= high)
        rng = random.Random(21526 + width)
        inputs = [(x, rng.randint(low, high)) for x in sorted(points)]
        inputs.extend((x, y) for x in (low, high) for y in (low, high, 1))
        inputs.extend((rng.randint(low, high), rng.randint(low, high)) for _ in range(12))
        expected = []
        for x, y in inputs:
            source.append(f"apply_ops({x}, {y})")
            values = [x * k for _, k in factors] + [x + k for k in sums] + [x + y, x * 5, x * 4]
            for v in values:
                if wrapped:
                    v = (v - low) % size + low
                expected.append(str(v) if low <= v <= high else "IntegerOverflow")
        self.source("\n".join(source))
        actual = self.command("run", "--target=v1").stdout.decode().splitlines()
        self.assertEqual(len(actual), len(expected))
        for i, (got, want) in enumerate(zip(actual, expected)):
            case, expr = divmod(i, len(expressions))
            self.assertEqual(got, want, (ty, expressions[expr], inputs[case]))

    def test_all_integer_widths_checked_and_wrapping(self):
        for width in (8, 16, 32, 64):
            for signed in (False, True):
                for wrapped in (False, True):
                    with self.subTest(width=width, signed=signed, wrapped=wrapped):
                        self.exercise(width, signed, wrapped)

    def test_named_forms_and_default_lowering(self):
        text = """
kernel(wrap int x, wrap int y) {
    a = isel(lea) x * 9
    b = isel(shift) x * 8
    c = isel(cmov) a if x > y else b
    d = x * 8
    return isel(lea) c + d
}
print(kernel(3, 2), kernel(-3, 2))
"""
        self.output(text, "51 -48\n")
        table = self.command("lower", "--forms").stdout
        for target in ["v1", "v2", "v3", "v4"]:
            self.assertIn(("x86-64-" + target).encode(), table)
            forms = self.command("lower", "--forms", "--target=" + target).stdout
            self.assertIn(("x86-64-" + target).encode(), forms)
            for choice in ["lea", "shift", "cmov"]:
                self.assertIn(f"isel({choice})".encode(), forms)
        lower = self.command("lower", "--forms", "main.q").stdout.decode()
        listing = self.command("build", "--asm").stdout.decode()
        code = re.split(r"(?m)^\S+:$", listing.split("kernel:\n")[1], 1)[0]
        for name in ["lea", "shl", "cmovne", "imul"]:
            self.assertIn(name, lower)
            self.assertIn(" " + name + " ", code)
        self.assertIn("*8]", code)

    def test_extended_register_addressing_and_pinned_stack(self):
        self.output("""
run_ops(int64 n) {
    r12 int64 x = n
    r13 int64 y = n + 1
    rbx int64 z = n - 2
    print(isel(lea) x * 2, isel(lea) x * 4, isel(lea) x * 8, isel(lea) x * 9)
    print(isel(lea) y * 3, isel(lea) y + x, isel(lea) x + y, isel(lea) y + 0, isel(lea) z * 9)
    print(isel(shift) z * 32, isel(shift) y * 4)
}
run_ops(19)
run_ops(-3)
""", "38 76 152 171\n60 39 39 20 153\n544 80\n-6 -12 -24 -27\n-6 -5 -5 -2 -45\n-160 -8\n")
        asm = self.command("build", "--asm").stdout
        for operand in [b"r12*8", b"r13+r12", b"r12+r13"]:
            self.assertIn(operand, asm)

    def test_scalar_selection_preserves_condition_order_and_literal_types(self):
        self.output("""
condition(int x) { print(x); return x > 1 }
choose_values(int n, uint8 u, bool flag, float real) {
    print(isel(cmov) u if condition(n) else 253)
    print(isel(cmov) 245 if flag else u, isel(cmov) true if flag else false)
    print(isel(cmov) real if flag else -0.0)
    print(isel(cmov) (wrap int) n + 3 if flag else (wrap int) n * 7)
    print(isel(cmov) -2 if n < 0 else (isel(cmov) 0 if n == 0 else 2))
}
choose_values(-1, 250, false, 4.5)
choose_values(3, 251, true, -1.5)
""", "-1\n253\n250 false\n-0.0\n-7\n-2\n3\n251\n245 true\n-1.5\n6\n2\n")

    def test_preflight_and_failure_order(self):
        self.output("""
mark(int x) { print(x); return x }
match isel(lea) mark(2147483647) + mark(1) { ok(v) => print(v) panic(e) => print(e) }
match isel(shift) mark(1073741824) * 2 { ok(v) => print(v) panic(e) => print(e) }
match isel(lea) mark(-2147483648) * 9 { ok(v) => print(v) panic(e) => print(e) }
""", "2147483647\n1\nIntegerOverflow\n1073741824\nIntegerOverflow\n-2147483648\nIntegerOverflow\n")

    def test_constant_folding_and_comptime(self):
        self.output("""
let k = 8
mut x = 10
print(isel(shift) x * k, isel(lea) x * (k + 1))
print(comptime isel(lea) 14 * 3, comptime isel(shift) 6 * 4)
print(comptime isel(cmov) 7 if true else 6)
print(isel(shift) 8 * 11, isel(lea) 3 * 7)
""", "80 90\n42 24\n7\n88 21\n")

    def test_bad_forms_never_fall_back(self):
        for expr, reason in [
            ("isel(lea) x * 7", "constant factor"),
            ("isel(lea) x * x", "constant factor"),
            ("isel(lea) x - 8", "unavailable"),
            ("isel(lea) 1.5 * 3.0", "integer operands"),
            ("isel(shift) x * 3", "power of two"),
            ("isel(shift) x * -8", "power of two"),
            ("isel(shift) x + 8", "unavailable"),
            ("isel(cmov) x + 2", "conditional expression"),
            ("isel(cmov) x if true else x+1", "possible failures"),
            ("isel(cmov) x if true else write(x)", "without effects"),
            ('isel(cmov) "a" if x == 0 else "b"', "scalar numeric"),
            ("isel(table) x", "unavailable"),
            ("isel(xxx) x * 9", "unavailable"),
        ]:
            with self.subTest(expr=expr):
                self.reject(f"write(y) {{print(y); return y}}\nx=8\nprint({expr})", reason)

    def test_packed_iteration_after_expansion(self):
        self.output("""
inline factor(int x) { return isel(lea) x * 9 }
items = [1,2,3,4,5,6,7,8,9,10]
t = 0
unroll(4) for item in items {
    t += factor(item)
    t += isel(shift) item * 8
}
print(t)
""", "935\n")

    def test_restored_forms_and_query_types(self):
        source = """
scale(int n) { return isel(lea) n * 5 }
amount(int n) { return isel(shift) n * 8 }
choose_one(int x, int y) { return isel(cmov) x if x > y else y }
print(scale(2), amount(5), choose_one(2,5), 39)
"""
        self.source(source)
        self.command("build", "-j1")
        self.source(source.replace("39", "41"))
        result = self.command("build", "-j4", "--timings")
        self.assertIn(b"reused syntax 3   checked 3   encoded 3", result.stderr)
        self.command("build", "--no-cache", "-o", "fresh")
        self.assertEqual((self.work / "main").read_bytes(), (self.work / "fresh").read_bytes())
        output = subprocess.check_output([self.work / "main"], timeout=5)
        self.assertEqual(output, b"10 40 5 41\n")
        sql = "select type,source(span) from exprs where kind='isel'"
        result = self.command("query", "--format", "json", sql)
        self.assertEqual(result.stdout.count(b'"int"'), 3)
        for form in ["lea", "shift", "cmov"]:
            self.assertIn(f"isel({form})".encode(), result.stdout)
