import os
import random
import re
import shutil
import subprocess

from support import CompilerCase


class SelectionRules(CompilerCase):
    def test_constant_floor_quotients_and_remainders(self):
        rng = random.Random(53848)
        for width in [8, 16, 32, 64]:
            for signed in [False, True]:
                with self.subTest(width=width, signed=signed):
                    ty = f"{'' if signed else 'u'}int{width}"
                    low = -(1 << (width - 1)) if signed else 0
                    high = low + (1 << width) - 1
                    divisors = {1, 2, 3, 5, 7, 8, 9, 29, 31, 60, 64, high // 2, high - 1, high}
                    if width >= 32:
                        divisors.update([65536, 123456789, 2147483647])
                    if width == 64:
                        divisors.update([1 << 32, (1 << 32) + 3, 1 << 50, (1 << 61) - 1])
                    divisors.update(rng.randint(2, high) for _ in range(8))
                    if signed:
                        divisors.update([-v for v in divisors if v != 1] + [low])
                    else:
                        divisors.update([(high >> 1) + 1, (high >> 1) + 2])
                    divisors = sorted(divisors)
                    expressions = []
                    source = []
                    for j, d in enumerate(divisors):
                        for prefix, expr in [("q", f"floordiv(x, {d})"), ("r", f"x % {d}")]:
                            name = f"{prefix}{j}"
                            source.append(f"{name}({ty} x) {{ isel {{avoid:[div]}} {{return {expr}}} }}")
                            expressions.append(f"{name}(x)")
                    source.append(f"verify({ty} x) {{")
                    for start in range(0, len(expressions), 8):
                        source.append("print(" + ", ".join(expressions[start:start + 8]) + ")")
                    source.append("}")
                    if width == 8:
                        points = range(low, high + 1)
                    else:
                        points = {low, low + 1, low + 2, high - 2, high - 1, high, 0, 1}
                        for d in divisors:
                            for n in (d, -d, low // d * d, high // d * d):
                                points.update(j for j in range(n - 1, n + 2) if low <= j <= high)
                        points.update(rng.randint(low, high) for _ in range(64))
                        points = sorted(points)
                    expected = []
                    for x in points:
                        source.append(f"verify({x})")
                        for d in divisors:
                            expected.extend((x // d, x % d))
                    self.source("\n".join(source))
                    numbers = list(map(int, self.command("run", "--target=v1").stdout.split()))
                    self.assertEqual(len(numbers), len(expected))
                    for i, (actual, want) in enumerate(zip(numbers, expected)):
                        row, col = divmod(i, 2 * len(divisors))
                        self.assertEqual(actual, want, (ty, points[row], divisors[col // 2], col % 2))

    def test_constant_minus_one_failure_and_wrap(self):
        for width in [8, 16, 32, 64]:
            low = -(1 << (width - 1))
            with self.subTest(width=width):
                self.output(f"""
quotient(int{width} x) {{ isel {{ avoid: [div] }} {{ return floordiv(x, -1) }} }}
remainder(int{width} x) {{ isel {{ avoid: [div] }} {{ return x % -1 }} }}
wrapped(wrap int{width} x) {{ isel {{ avoid: [div] }} {{ return floordiv(x, -1) }} }}
match quotient({low}) {{ ok(v) => print(v) panic(e) => print(e) }}
print(quotient({low + 1}), remainder({low}), wrapped({low}))
""", f"IntegerOverflow\n{-low - 1} 0 {low}\n")

    def test_float_division_preserves_exact_bits(self):
        self.output("""
small(int8 x) { isel { avoid: [div] } { return x / -4 } }
half(float x) { isel { avoid: [div] } { return x / 2.0 } }
quarter(double x) { isel { avoid: [div] } { return x / -4.0 } }
twice(double x) { isel { avoid: [div] } { return x / 0.5 } }
print(small(3), small(0), half(-0.0), half(1.401298464324817e-45))
print(quarter(0.0), quarter(-0.0), twice(5e-324), twice(1.7976931348623157e308))
""", "-0.75 -0.0 -0.0 0.0\n-0.0 0.0 1e-323 inf\n")
        code = self.command("build", "--asm").stdout.decode()
        self.assertIn("mulss", code)
        self.assertIn("mulsd", code)
        self.assertNotRegex(code, r"\bdivs[sd] ")

    def test_rules_are_lexical_and_preference_order_is_stable(self):
        self.output("""
choose(int x, int y) {
    isel { prefer: [lea, shift, cmov] } {
        a = x * 8
        isel { prefer: [shift, lea] } {
            b = x * 8
            c = a if y > x else b
            print(a, b, c)
        }
        d = x * 8
        print(d)
    }
    return x * 8
}
print(choose(7, 5))
""", "56 56 56\n56\n56\n")
        code = self.command("lower").stdout.decode()
        forms = re.findall(r"line \d+  (lea|shl|cmovne|imul)\b", code)
        self.assertEqual(forms, ["lea", "shl", "cmovne", "lea", "imul"])

    def test_division_policy_is_local_to_explicit_block(self):
        text = """
optimized(int64 x) {
    isel { prefer: [lea, bmi2], avoid: [div, gather, microcoded] } {
        return floordiv(x, 5) + x % -9
    }
}
ordinary(int64 x) { return floordiv(x, 5) + x % -9 }
print(optimized(43), ordinary(43))
"""
        self.output(text, "6 6\n")
        code = self.command("build", "--asm").stdout.decode()
        selected = re.split(r"(?m)^\S+:$", code.split("optimized:\n")[1], 1)[0]
        regular = re.split(r"(?m)^\S+:$", code.split("ordinary:\n")[1], 1)[0]
        self.assertNotRegex(selected, r"\bi?div\b")
        self.assertIn("mul rdx", selected)
        self.assertIn("idiv", regular)

    def test_explicit_bmi2_and_ordinary_fallback(self):
        self.source("""
shift(int x, int n) {
    isel { prefer: [bmi2] } { return x >> n }
}
print(shift(-10, 2))
""")
        self.assertIn(b"sarx", self.command("lower", "--target=v3").stdout)
        old = self.command("lower", "--target=v2").stdout
        self.assertNotIn(b"sarx", old)
        self.assertIn(b"sar", old)
        self.assertEqual(self.command("run", "--target=v1").stdout, b"-3\n")
        self.source("x=5\nprint(isel(bmi2) x << 2)")
        self.assertIn(b"BMI2 target", self.command("build", "--target=v2", status=1).stderr)
        for target in ["v3", "v4"]:
            asm = self.command("build", "--target=" + target, "--asm").stdout
            self.assertIn(b"shlx", asm)
            self.assertNotIn(b"xgetbv", asm)

    def test_bmi2_shift_boundaries(self):
        for width in [8, 16, 32, 64]:
            for signed in [False, True]:
                ty = f"{'' if signed else 'u'}int{width}"
                size = 1 << width
                low = -size // 2 if signed else 0
                high = low + size - 1
                source = [f"shift({ty} x, {ty} n) {{"]
                for operator in ["<<", ">>"]:
                    source.append(f"match isel(bmi2) x {operator} n {{ok(v)=>print(v) panic(e)=>print(e)}}")
                source += [f"wx = (wrap {ty})x", f"wn = (wrap {ty})n",
                           "print(isel(bmi2) wx << wn, isel(bmi2) wx >> wn)", "}"]
                expected = []
                for x in [low, low + 1, 1, 7, high // 2, high]:
                    for n in [low, 0, 1, 2, width - 1, width, width + 1, high]:
                        source.append(f"shift({x}, {n})")
                        k = n % width
                        if 0 <= n < width:
                            expected.append(str(x << k) if low <= x << k <= high else "IntegerOverflow")
                            expected.append(str(x >> k))
                        else:
                            expected.extend(["InvalidShift", "InvalidShift"])
                        expected.append(str(((x << k) - low) % size + low))
                        expected.append(str(x >> k))
                with self.subTest(ty=ty):
                    self.source("\n".join(source))
                    got = self.command("run", "--target=v3").stdout.decode().split()
                    self.assertEqual(got, expected)

    def test_guard_matches_bmi2_alone_and_only_when_reachable(self):
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("qemu-x86_64 is unavailable")

        def run(model, expected, code=0):
            p = subprocess.run([emulator, "-cpu", model, self.work / "main"], capture_output=True, timeout=8)
            self.assertEqual(p.returncode, code, p.stderr)
            self.assertEqual(p.stdout, expected)
            if code:
                self.assertIn(b"UnsupportedCpu", p.stderr)

        self.source("x=-11\nprint(isel(bmi2) x >> 2)")
        self.command("build")
        run("max,-bmi2", b"", 1)
        run("max,-avx,-avx2,-popcnt,-fma", b"-3\n")
        self.source("x=4\nif false { print(isel(bmi2) x << 1) }\nprint(x)")
        self.command("build")
        run("max,-bmi2", b"4\n")
        self.source("""
x = 11
dispatch(bmi2, default) {
    isel { prefer: [bmi2] } { print(x << 2) }
}
""")
        self.assertIn(b"shlx", self.command("build", "--asm").stdout)
        run("max,-bmi2", b"44\n")
        run("max,-avx", b"44\n")

    def test_avoid_errors_name_the_source_line(self):
        for expression in ["floordiv(x, y)", "x % y", "gcd(x,y)", "x / 3", "x / y"]:
            with self.subTest(expression=expression):
                self.source(f"f(int x, int y) {{\nisel {{avoid:[div]}} {{\nreturn {expression}\n}}\n}}\nprint(f(4,3))")
                result = self.command("check", status=1)
                self.assertIn(b"main.q:3:", result.stderr)
                self.assertIn(b"cannot avoid division", result.stderr)
        self.reject("isel { avoid:[microcoded] } { x=1.0; y=sqrt(x) }", "microcoded square root")
        self.reject("isel { avoid:[div] } { print(123) }", "runtime helper")
        self.reject("isel {prefer:[lea,lea]} {}", "duplicate isel")
        self.reject("isel {prefer:[lea],prefer:[shift]} {}", "duplicate isel")
        self.reject("isel {avoid:[unknown]} {}", "unknown isel")
        self.reject("isel {prefer:[unknown]} {}", "unknown isel")
        self.reject("isel {force:[lea]} {}", "prefer or avoid")

    def test_inline_constant_change_invalidates_fragment(self):
        text = """
inline by(int64 x) { isel {avoid:[div]} {return floordiv(x, 7)} }
take(int64 x) { return by(x) }
print(take(132))
"""
        self.output(text, "18\n")
        self.source(text.replace("7", "9"))
        result = self.command("build", "--timings")
        self.assertIn(b"reused syntax", result.stderr)
        self.command("build", "--no-cache", "-o", "fresh")
        self.assertEqual((self.work / "main").read_bytes(), (self.work / "fresh").read_bytes())
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), b"14\n")
