import itertools
import math
import random
import struct

import test_native
import test_native_integer
import test_native_intrinsics
import test_pointers
import test_units
from test_native_cross import CrossCase, TARGETS


class CrossReal(CrossCase):
    variants = CrossCase.output
    test_double_to_integer = test_native.Native.test_double_to_integer
    test_constant_mode_and_runtime_agreement = test_native_integer.IntegerHelpers.test_constant_mode_and_runtime_agreement
    test_select_is_eager_and_ordered = test_native_intrinsics.Intrinsics.test_select_is_eager_and_ordered
    test_qualified_intrinsics_and_exact_rounding = test_native_intrinsics.Intrinsics.test_qualified_intrinsics_and_exact_rounding
    test_contextual_operand_width = test_native_intrinsics.Intrinsics.test_contextual_operand_width
    test_scalar_types = test_pointers.SafePointers.test_scalar_types
    test_float_scales_keep_fractions_and_explicit_rounding = (
        test_units.Units.test_float_scales_keep_fractions_and_explicit_rounding
    )

    def test_comparisons_and_conditional_branches(self):
        for kind in ["double", "float"]:
            cases = [
                ("0.0", 0.0), ("-0.0", -0.0), ("-1.0", -1.0), ("2.0", 2.0),
                ("1.0 / z", math.inf), ("-1.0 / z", -math.inf), ("z / z", math.nan),
            ]
            source = [f"compare({kind} a, {kind} b) {{", "print(a == b, a != b, a < b, a > b, a <= b, a >= b)"]
            for operator in ["==", "!=", "<", ">", "<=", ">="]:
                source.append(f"if a {operator} b {{ print(1) }} else {{ print(0) }}")
            source += ["}", f"{kind} z = 0.0"]
            expected = []
            for (x, a), (y, b) in itertools.product(cases, repeat=2):
                source.append(f"compare({x}, {y})")
                results = [a == b, a != b, a < b, a > b, a <= b, a >= b]
                expected.append(" ".join(str(v).lower() for v in results))
                expected.extend(str(int(v)) for v in results)
            with self.subTest(kind=kind):
                self.output("\n".join(source), "\n".join(expected) + "\n")

    def test_dynamic_shortest_decimal(self):
        rng = random.Random(72531)
        for kind, fmt, shift, limit in [("float", "f", 23, 255), ("double", "d", 52, 2047)]:
            bits = [(n << shift) + d for n in (0, 1, 2, limit // 2, limit // 2 + 1, limit - 1, limit)
                    for d in (-1, 0, 1) if 0 <= (n << shift) + d < limit << shift]
            bits += [rng.randrange(limit << shift) for _ in range(350)]
            size = struct.calcsize(fmt)
            values = [struct.unpack("<" + fmt, x.to_bytes(size, "little"))[0] for x in bits]
            values += [1e-5, 1e-4, 0.03125, 1e15, 1e16, math.pi, -0.0, -1e-37]
            values[1::2] = [-x for x in values[1::2]]
            self.source(f"show({kind} x) {{ print(x) }}\n" + "\n".join(f"show({x!r})" for x in values))
            expected = self.command("run").stdout
            if fmt == "d":
                self.assertEqual(expected.decode().splitlines(), list(map(str, values)))
            else:
                self.assertEqual(len(values), len(expected.splitlines()))
                for x, text in zip(values, expected.splitlines()):
                    self.assertEqual(struct.pack("<f", float(text)), struct.pack("<f", x))
            for target in TARGETS:
                with self.subTest(kind=kind, target=target):
                    image, listing = self.build(target, "--asm")
                    self.assertIn(b"rt_real_prefix", listing)
                    self.assertEqual(image, self.build(target, "--no-cache")[0])
                    self.expect(target, expected)

    def test_word_to_float_and_division(self):
        rng = random.Random(9948)
        for kind, top in [("int16", 32767), ("uint16", 65535), ("int", 2147483647),
                          ("uint32", 4294967295), ("int64", 2**63 - 1), ("uint64", 2**64 - 1)]:
            division = "x / y" if top < 2**32 else "(double)x / (double)y"
            code = [f"check({kind} x, {kind} y) {{ print((float)x, (double)x, {division}) }}"]
            nums = [0, 1, 2, 3, top // 2, top]
            if top > 2**53:
                nums.extend([2**53 - 1, 2**53, 2**53 + 1, 2**62 + 2**38 + 1])
            if top > 2**63:
                nums.extend([2**63, 2**63 + 2**39 + 1])
            pairs = list(itertools.product(nums, nums[1:]))
            pairs += [(rng.randint(0, top), rng.randint(1, top)) for _ in range(16)]
            code += [f"check({x}, {y})" for x, y in pairs]
            self.source("\n".join(code))
            expected = self.command("run").stdout
            for target in TARGETS:
                with self.subTest(kind=kind, target=target):
                    self.build(target)
                    self.expect(target, expected)

    def test_mixed_arguments_and_results(self):
        for count in [0, 3, 7, 8, 9, 12]:
            items = [("int", str(i * 13)) for i in range(count)]
            items += [("str", '"hi"')]
            for k in range(20):
                items.insert(k * 2 if k < 5 else k, ("float" if k % 2 else "double", str((k + 1) * 0.125)))
            header = ", ".join(f"{kind} a{i}" for i, (kind, _) in enumerate(items))
            values = ", ".join(value for _, value in items)
            refs = ", ".join(f"a{i}" for i in range(len(items)))
            for leaf in [True, False]:
                body = "" if leaf else f"print({refs})"
                source = f"noinline check({header}) {{ {body}\nreturn a19 + (float)a0 }}\nprint(check({values}))"
                self.source(source)
                expected = self.command("run").stdout
                for target in TARGETS:
                    with self.subTest(integers=count, leaf=leaf, target=target):
                        self.build(target)
                        self.expect(target, expected)

    def test_leaf_float_instructions_and_no_implicit_fusion(self):
        self.source("""
separate(double x, double y, double z) { return x * y + z }
combined(float x, float y, float z) { return fma(x, y, z) }
root(float x) { return sqrt(abs(x)) }
print(separate(1.0000000000000002, 0.9999999999999998, -1.0))
print(combined(1.0000001192092896, 0.9999998807907104, -1.0), root(-16.0))
""")
        for target in TARGETS:
            with self.subTest(target=target):
                listing = self.build(target, "--asm")[1].decode()
                ops = {"separate": ["fmul", "fadd"], "combined": ["fmadd"], "root": ["fabs", "fsqrt"]}
                for name, expected in ops.items():
                    text = listing.split("\n" + name + ":\n", 1)[1].split("  ret\n", 1)[0]
                    lines = text.splitlines()[:-1]
                    mnemonics = [line.split()[2].split(".")[0] for line in lines]
                    self.assertEqual(mnemonics, expected)
                flag = "--target=" + target
                fma = b"fmadd" if target == "aarch64" else b"fmadd.s"
                self.assertIn(fma, self.command("lower", "--forms", flag).stdout)
                self.assertIn(fma, self.command("lower", flag).stdout)
                self.expect(target, b"0.0\n-1.4210855e-14 4.0\n")

    def test_float_arguments_survive_neon_scratch(self):
        self.source("""
keep(double a, double b, double c, str text, uint64 m) {
    n = text.count("a") + popcount(m)
    return ((double)n + a) + (b * c)
}
print(keep(0.5,1.0,2.0,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",7))
""")
        for target in TARGETS:
            with self.subTest(target=target):
                listing = self.build(target, "--asm")[1]
                if target == "aarch64":
                    self.assertIn(b"cmeq ", listing)
                    self.assertIn(b"cnt ", listing)
                self.expect(target, b"69.5\n")

    def test_float_register_updates_and_aliases(self):
        self.output("""
calc(double a, double b, float c) {
    x = a + b
    for i in 1..10 {
        x = fma(x, a, b)
        c = c * 2.0
    }
    return x + (double)c
}
alias(double a, double b) {
    p = &a
    *p *= b
    return a * b
}
print(calc(2.0, 1.0, 0.25), alias(3.0, 4.0))
""", "4351.0 48.0\n")

    def test_special_values_and_real_divisors(self):
        for kind, tiny, huge in [("double", "5e-324", "1.7976931348623157e308"),
                                 ("float", "1.4e-45", "3.4028235e38")]:
            code = [f"pair({kind} a, {kind} b) {{",
                    "print(a + b, a - b, a * b, a / b, -a, +b, sqrt(a), abs(b))",
                    "match floordiv(a, b) { ok(v) => print(v) panic(e) => print(e) }",
                    "match a % b { ok(v) => print(v) panic(e) => print(e) }",
                    "}", f"{kind} z = 0.0", f"{kind} small = {tiny}"]
            values = ["0.0", "-0.0", "3.0", "-4.5", "-1.0 / z", "z / z",
                      tiny, huge, f"-{tiny}", "3.0 * small"]
            code += [f"pair({x}, {y})" for x, y in itertools.product(values, repeat=2)]
            self.source("\n".join(code))
            expected = self.command("run").stdout
            for target in TARGETS:
                with self.subTest(kind=kind, target=target):
                    self.build(target)
                    self.expect(target, expected)
