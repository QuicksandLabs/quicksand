import random
import re
import shutil
import subprocess

from support import CompilerCase


class NativeRegisterAllocation(CompilerCase):
    def test_leaf_loop_uses_only_volatile_registers(self):
        self.output("""
compute(int count, wrap int seed) {
    wrap int mix = 0
    for i in 1..count {
        seed = seed * 1664525 + 1013904223
        mix ^= seed
    }
    return mix
}
print(compute(1, 0), compute(2, 0))
""", "1013904223 2067716717\n")
        self.command("build", "--target=v1")
        if not shutil.which("objdump"):
            self.skipTest("objdump is unavailable")
        code = subprocess.check_output(["objdump", "-D", "-b", "binary", "-m", "i386:x86-64",
                                       "-M", "intel", self.work / "main"], text=True, timeout=5)
        loop = re.search(r"imul\s+[^\n]*0x19660d.*?jle\s+", code, re.S)
        self.assertIsNotNone(loop)
        self.assertNotRegex(loop.group(), r"\[|\b(?:[er]bp|r1[45]d?)\b")

    def test_leaf_register_pressure_branching_and_calls(self):
        rng = random.Random(36746)
        for bits in [32, 64]:
            ty = f"wrap int{bits}"
            names = list("abcdefghijk")
            args = ", ".join(ty + " " + name for name in names)
            program = [f"run(int n, {args}) {{", "for step in 1..n {"]
            rounds = []
            for step in range(7):
                prefix = "if likely" if step % 2 else "if unlikely"
                x, y, z, t = rng.sample(names, 4)
                rounds.append((x, y, z, t))
                program += [f"{prefix} {x} < {y} {{ {z} = ({x} - {z}) * {y} + {t} }}",
                            f"else {{ {t} ^= {z} * {t} + {x} - {y} }}",
                            f"{x} = {t} * {z} + {x}", f"{y} = {t} - {y} * {x}"]
            program += ["}", "return " + " ^ ".join(names), "}"]
            expected = []
            low = -(1 << (bits - 1))

            def wrap(value):
                return (value - low) % (1 << bits) + low

            for n in range(32):
                v = {name: rng.randrange(low, -low) for name in names}
                program.append(f"print(run({n}, " + ", ".join(map(str, v.values())) + "))")
                for _ in range(n):
                    for x, y, z, t in rounds:
                        if v[x] < v[y]:
                            v[z] = wrap((v[x] - v[z]) * v[y] + v[t])
                        else:
                            v[t] = wrap(v[t] ^ (v[z] * v[t] + v[x] - v[y]))
                        v[x] = wrap(v[t] * v[z] + v[x])
                        v[y] = wrap(v[t] - v[y] * v[x])
                result = 0
                for value in v.values():
                    result ^= value
                expected.append(str(result))
            with self.subTest(bits=bits):
                source = "\n".join(program)
                self.output(source, "\n".join(expected) + "\n")
                self.output(source + "\nprint([0])", "\n".join(expected) + "\n[0]\n")

    def test_helper_arguments_survive_capacity_and_copy_on_write_paths(self):
        listings=[]
        cases = [
            ("bool", "X % 3 == 0", lambda i: str(i % 3 == 0).lower()),
            ("int8", "(int8) ((X & 255) - 128)", lambda i: (i & 255) - 128),
            ("uint8", "(uint8) (X & 255)", lambda i: i & 255),
            ("int16", "(int16) (X - 1024)", lambda i: i - 1024),
            ("uint16", "(uint16) (X * 3)", lambda i: i * 3),
            ("int", "X * 17 - 7", lambda i: i * 17 - 7),
            ("uint32", "(uint32) (X + 3000)", lambda i: i + 3000),
            ("int64", "(int64) X * 4294967297", lambda i: i * 4294967297),
            ("uint64", "(uint64) X * 4294967297", lambda i: i * 4294967297),
            ("float", "(float) X * 0.5", lambda i: i * 0.5),
            ("double", "(double) X * 0.125", lambda i: i * 0.125),
        ]
        for ty, expr, value in cases:
            code = f"""
inline build(int n) {{
    list({ty}) xs = []
    for i in 0..n {{ xs.append({expr.replace("X", "i")}) }}
    return xs
}}
check(int n) {{
    xs = build(n)
    whole = xs[:]
    backwards = xs[:]
    whole[n - 1] = {expr.replace("X", "(n + 1)")}
    backwards[n - n] = {expr.replace("X", "(n + 2)")}
    print(xs.len(), xs[0], xs[n-1], xs[n], whole[n-1], backwards[0], backwards[1])
}}
"""
            expected = []
            for n in [7, 31, 32, 33, 255, 1023, 4095, 4096, 4097, 9999]:
                code += f"check({n})\n"
                expected.append(" ".join(str(x) for x in [
                    n + 1, value(0), value(n-1), value(n), value(n+1), value(n+2), value(1),
                ]))
            with self.subTest(ty=ty):
                self.output(code, "\n".join(expected) + "\n")
                listings.append((ty,code))
        # Keep the original execution replay sequence stable across all
        # widths, then independently inspect the native layouts.
        for ty,code in listings:
            with self.subTest(layout=ty):
                self.source(code)
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"<rt_snapshot_unique_span>",listing)
                for name in (b"rt_view_packed",b"rt_view_slice",b"rt_copy_packed",b"rt_drop_slice"):
                    self.assertNotIn(b"<"+name+b">",listing)

    def test_inlined_slice_storage_is_counted_in_static_heap_bound(self):
        source="""
inline make(int n) {
    return [n,n+1,n+2,n+3]
}
noinline work(int n) heap(64,static) {
    xs=make(n)
    part=xs[1:]
    part[0]=99
    print(xs,part)
}
work(5)
"""
        self.output(source,"[5, 6, 7, 8] [99, 7, 8]\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.source(source.replace("heap(64,static)","heap(32,static)"))
        self.assertIn(b"heap bound of 64 bytes",self.command("build",status=1).stderr)

    def test_checked_local_reuse_and_exception_edges(self):
        program = """
inline kernel(int n, int scale, int divisor) {
    x = n
    match (n + 1) * scale - 3 {
        ok(next) => { x = next }
        panic(e) => print(n, e, x)
    }
    match floordiv(x, divisor) {
        ok(v) => print(x, v, x % divisor)
        panic(e) => print(n, e, x)
    }
    return x
}
"""
        rng = random.Random(2857)
        expected = []
        signed = [-(1 << 31), -2147483647, -32768, -2, -1, 0, 1, 3, 32767, 65536, 2147483647]
        signed.extend(rng.randint(-(1 << 31), (1 << 31) - 1) for _ in range(9))
        for n in signed:
            for scale in [-2147483648, -1, 0, 1, 2, 19, 2147483647]:
                divisor = rng.choice([0, -1, 1, 2, 5, -7, 2147483647])
                program += f"print(kernel({n}, {scale}, {divisor}))\n"
                product = (n + 1) * scale
                if n == 2147483647 or product > 2147483647 or product - 3 < -2147483648:
                    x = n
                    expected.append(f"{n} IntegerOverflow {x}")
                else:
                    x = product - 3
                if divisor == 0:
                    expected.append(f"{n} DivisionByZero {x}")
                elif x == -2147483648 and divisor == -1:
                    expected.append(f"{n} IntegerOverflow {x}")
                else:
                    expected.append(f"{x} {x // divisor} {x % divisor}")
                expected.append(str(x))
        self.output(program, "\n".join(expected) + "\n")

    def test_cursor_operands_preserve_checked_and_wrapping_math(self):
        rng = random.Random(40627)
        for width in [32, 64]:
            for signed in [True, False]:
                ty = f"{'' if signed else 'u'}int{width}"
                low = -(1 << (width - 1)) if signed else 0
                high = low + (1 << width) - 1
                values = [low, low + 1, 0, 1, 2, high - 1, high]
                values += [rng.randint(low, high) for _ in range(5)]
                if signed:
                    values += [-1, -2]
                text = [f"check({ty} a, list({ty}) xs) {{", "unroll(3) for b in xs {"]
                for op, name in [("+", "add"), ("-", "sub"), ("*", "mul")]:
                    text.append(f"match a {op} b {{ ok(v) => print(v) panic(p) => print(p) }}")
                    text.append(f'match checked_{name}(a, b) {{ ok(v) => print(v) none => print("none") }}')
                    text.append(f"print(wrapping_{name}(a, b))")
                text += ['print(a & b, b | a, b ^ a)', '}', '}', f"list({ty}) items = {values}"]
                expected = []
                for a in values:
                    text.append(f"check({a}, items)")
                    for b in values:
                        for result in [a + b, a - b, a * b]:
                            expected.append(str(result) if low <= result <= high else "IntegerOverflow")
                            expected.append(str(result) if low <= result <= high else "none")
                            expected.append(str((result - low) % (1 << width) + low))
                        expected.append(f"{a & b} {b | a} {b ^ a}")
                with self.subTest(ty=ty):
                    self.output("\n".join(text), "\n".join(expected) + "\n")
                    self.assertIn(b"arithmetic memory operand", self.command("lower").stdout)

    def test_packed_unrolled_traversal_offsets(self):
        for ty, values in [
            ("bool", [True, False, True]),
            ("int8", [-128, -2, 1, 127]),
            ("uint8", [0, 1, 255]),
            ("int16", [-32768, 1, 32767]),
            ("uint16", [0, 256, 65535]),
            ("int", [-2147483648, -2, 1, 2147483647]),
            ("uint32", [0, 2147483648, 4294967295]),
            ("int64", [-9223372036854775808, -8, 0, 9223372036854775807]),
            ("uint64", [0, 1, 9223372036854775808, 18446744073709551615]),
            ("float", [-2.5, -1.0, 0.0, 3.25]),
            ("double", [-3.25, 1.0, 2.75]),
        ]:
            code = []
            expected = []
            for length in [0, 1, 2, 3, 5, 7, 8, 11, 16, 17, 31, 32, 33]:
                xs = (values * 12)[:length]
                code.append(f"list({ty}) xs{length} = {str(xs).lower()}")
                for factor in [3, 8, 16]:
                    code.append(f"unroll({factor}) for x in xs{length} {{ print(x) }}")
                    expected.extend(str(x).lower() for x in xs)
            with self.subTest(ty=ty):
                self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_failed_updates_keep_the_old_accumulator(self):
        self.output("""
xs = [2147483647, 1, -2, 3, -9, -2147483648, -2147483648, 11]
total = 0
unroll(3) for x in xs {
    match total + x {
        ok(next) => { total = next }
        panic(e) => print(e, total, x)
    }
}
print(total)
""", "IntegerOverflow 2147483647 1\nIntegerOverflow 2147483645 3\n"
     "IntegerOverflow -12 -2147483648\n-1\n")

    def test_widened_and_floating_loads_stay_separate(self):
        self.output("""
list(int16) small = [-123, 33, 32767, -32768]
list(float) xs = [0.25, 0.5, 1.0]
int64 total = 0
double sum = 0.0
unroll(4) for x in small { total += (int64) x }
unroll(4) for x in xs { sum += (double) x }
print(total, sum)
""", "-91 1.75\n")
        self.assertNotIn(b"arithmetic memory operand", self.command("lower").stdout)

    def test_nested_cursor_offsets_break_continue_and_reuse(self):
        text = """
xs = [i - 18 for i in 0..46]
ys = [i * 3 for i in 0..12]
total = 0
unroll(8) for x in xs {
    if unlikely x == -6 { continue }
    unroll(3) for y in ys {
        if y == 9 { continue }
        if y > x + 12 { break }
        total += x * y
        total += x + y
    }
    if x == 23 { break }
}
print(total)
unroll(4) for x in xs[:] {
    unroll(5) for y in ys[:] { total -= x - y }
}
print(total)
"""
        xs = [i - 18 for i in range(47)]
        ys = [i * 3 for i in range(13)]
        first = sum(x * y + x + y for x in xs if x != -6 and x <= 23 for y in ys if y != 9 and y <= x + 12)
        second = first - sum(x - y for x in xs[:] for y in ys[:])
        self.output(text, f"{first}\n{second}\n")
        listing=self.command("build","--asm","--no-cache").stdout
        for name in (b"rt_view_packed",b"rt_move_view_packed",b"rt_view_slice",b"rt_snapshot_unique_span"):
            self.assertNotIn(b"<"+name+b">",listing)

    def test_saved_register_reuse_with_disjoint_loops_and_aliases(self):
        rng = random.Random(34417)
        functions = ["noinline passthrough(wrap int x) { return x }",
                     "inline evolve(wrap int x, wrap int k) { return x * 1664525 + k }"]
        code = ["kernel(int limit, wrap int seed) {", "wrap int carry = seed"]
        expected = []
        state = -712239

        def wrap(x):
            return (x + (1 << 31)) % (1 << 32) - (1 << 31)

        for k in range(24):
            factor = rng.choice([1, 2, 3, 4, 7, 8])
            stop = rng.randint(2, 28)
            bias = rng.randrange(-10000, 10000)
            code.append(f"""
    v{k} = carry + {bias}
    list(wrap int) xs{k} = []
    unroll({factor}) for j in 1..limit {{
        if unlikely j > {stop} {{ break }}
        v{k} = evolve(v{k}, carry)
        if j % 3 == 0 {{ continue }}
        xs{k}.append(v{k})
    }}
    unroll({factor}) for x in xs{k} {{ carry ^= x }}
    if likely v{k} != carry {{ carry = passthrough(carry + v{k}) }}
    print(carry, xs{k}.len(), seed)
""")
            value = wrap(state + bias)
            items = []
            for j in range(1, stop + 1):
                value = wrap(value * 1664525 + state)
                if j % 3:
                    items.append(value)
            for x in items:
                state = wrap(state ^ x)
            if state != value:
                state = wrap(state + value)
            expected.append(f"{state} {len(items)} -712239")
        code += ["return carry", "}", "print(kernel(31, -712239))"]
        expected.append(str(state))
        self.output("\n".join(functions + code), "\n".join(expected) + "\n")

    def test_rebuilt_return_layout_changes_cursor_stride(self):
        source = """
items(int n) {
    xs = [i * 3 - 5 for i in 0..n]
    return RESULT
}
main() {
    xs = items(13)
    wrap int total = 0
    unroll(4) for x in xs { total = total * 31 + (wrap int) x }
    print(total)
}
"""
        values = [i * 3 - 5 for i in range(14)]
        for expression, items in [("xs", values), ("xs[2:]", values[2:]),
                                  ("xs[:-1]", values[:-1]), ("copy(xs)", values)]:
            expected = 0
            for x in items:
                expected = (expected * 31 + x + (1 << 31)) % (1 << 32) - (1 << 31)
            with self.subTest(expression=expression):
                self.source(source.replace("RESULT", expression))
                self.command("build", "-j", "4")
                binary = self.work / "main"
                self.assertEqual(int(subprocess.check_output([binary], timeout=5)), expected)
                warm = binary.read_bytes()
                self.command("build", "--no-cache", "-j", "1")
                self.assertEqual(warm, binary.read_bytes())

    def test_unrolled_add_uses_machine_memory_operands(self):
        self.output("""
list(wrap int) xs = [1, 2, 3, 4, 5, 6, 7]
wrap int sum = 0
unroll(4) for x in xs { sum += x }
print(sum)
""", "28\n")
        self.command("build", "--target=v1")
        if not shutil.which("objdump"):
            self.skipTest("objdump is unavailable")
        assembly = subprocess.check_output(["objdump", "-D", "-b", "binary", "-m", "i386:x86-64",
                                            "-M", "intel", self.work / "main"], text=True, timeout=5)
        pattern = r"add\s+(\w+),DWORD PTR \[(\w+)(?:\+0x([0-9a-f]+))?\]"
        addresses = {}
        for dst, base, offset in re.findall(pattern, assembly):
            addresses.setdefault((dst, base), []).append(int(offset or "0", 16))
        self.assertTrue(any(offsets[:4] == [0, 4, 8, 12] for offsets in addresses.values()), addresses)
