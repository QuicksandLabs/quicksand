import random
import re
import shutil
import struct
import subprocess

from support import CompilerCase


class NativeInterleave(CompilerCase):
    def test_scalar_types_forward_reverse_and_strided(self):
        for ty, values in [
            ("bool", [False, True, True]),
            ("int8", [-128, -1, 0, 1, 127]),
            ("uint8", [0, 1, 128, 255]),
            ("int16", [-32768, -255, 0, 2, 32767]),
            ("uint16", [0, 1, 128, 257, 65535]),
            ("int", [-2147483648, -1, 2, 2147483647]),
            ("uint32", [0, 1, 2147483648, 4294967295]),
            ("int64", [-9223372036854775808, -1, 2, 9223372036854775807]),
            ("uint64", [0, 1125899906842624, 18446744073709551615]),
            ("float", [-1.75, 0.0, 0.5, 123.25]),
            ("double", [-1.75, 0.0, 0.5, 123.25]),
        ]:
            lines = [f"show(list({ty}) xs) {{ interleave(4) for x in xs {{ print(x) }} }}"]
            expected = []
            for length in range(14):
                xs = (values * 5)[:length]
                lines += [f"list({ty}) xs{length} = {str(xs).lower()}",
                          f"interleave(4) for x in xs{length} {{ print(x) }}",
                          f"show(xs{length}[1:])", f"show(xs{length}[:-1])"]
                expected.extend(str(x).lower() for x in xs + xs[1:] + xs[:-1])
            with self.subTest(ty=ty):
                self.output("\n".join(lines), "\n".join(expected) + "\n")

    def test_group_sizes_and_nested_iteration(self):
        for factor in [1, 2, 3, 4, 5, 8, 16, 17, 33]:
            source = f"""
check(int n) {{
    xs = [i * 3 - 11 for i in 1..n]
    ys = [i - 7 for i in 0..10]
    total = 0
    peel(2) interleave({factor}) for x in xs {{
        if unlikely x == 4 {{ continue }}
        interleave(3) for y in ys[:] {{
            if y == 1 {{ continue }}
            if x < y {{ break }}
            total += x * 2 - y
            total += x + y
        }}
        if x > 98 {{ break }}
    }}
    print(total)
}}
for n in 0..72 {{ check(n) }}
"""
            expected = []
            for n in range(73):
                total = 0
                for i in range(1, n + 1):
                    x = i * 3 - 11
                    if x == 4:
                        continue
                    for y in range(-7, 4):
                        if y == 1:
                            continue
                        if x < y:
                            break
                        total += 3 * x
                    if x > 98:
                        break
                expected.append(str(total))
            with self.subTest(factor=factor):
                self.output(source, "\n".join(expected) + "\n")

    def test_inline_slice_bounds_remain_packed_after_expansion(self):
        self.source("""
inline total(list(int) xs) {
    answer = 0
    for x in xs[:] { answer += x }
    return answer
}
outer(list(int) xs) {
    result = 0
    peel(2) interleave(3) for x in xs {
        result += x + total(xs)
    }
    print(result)
}
outer([1,2,3,4,5,6])
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"147\n")
            report=self.command("lower",*flags).stdout
            self.assertIn(b"call outer, typed argument frame ABI, packed list arguments",report)
            self.assertIn(b"peel(2), interleave(3)",report)
            self.assertEqual(report,self.command("lower","--no-cache",*flags).stdout)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_view_words>",b"<rt_view>",b"<rt_drop>",b"<rt_clone>",b"<rt_copy_packed>"):
                self.assertNotIn(helper,listing)

    def test_source_order_bounds_budget_and_inline_failures(self):
        source = """
inline observe(int x) {
    print(x)
    return x + 10
}
inline run(list(int) xs, int n) {
    sum = 0
    interleave(4) for x in xs bound(n) {
        if x == 2 { continue }
        if unlikely x == 3 { return sum }
        if x == 4 { break }
        sum += observe(x)
    }
    return sum
}
for n in 0..9 {
    match run([1,2,3,2147483647], n) { ok(v) => print(v) panic(p) => print(p) }
    match run([2,4,1,2147483647], n) { ok(v) => print(v) panic(p) => print(p) }
    match run([5,1,1,2147483647,3], n) { ok(v) => print(v) panic(p) => print(p) }
}
apply (budget = Fuel(7)) {
    match run([0,1,2,3,4,5,6,7], 9) { ok(v) => print(v) err(e) => {} }
}
"""
        self.source(source.replace("interleave(4)", ""))
        expected = self.command("run").stdout
        self.assertIn(b"LoopBoundExceeded", expected)
        self.assertIn(b"IntegerOverflow", expected)
        self.source(source)
        self.assertEqual(self.command("run").stdout, expected)

    def test_wide_text_code_units_and_utf8_bytes(self):
        text = "é abc 🎻 雪ß"
        units = [v[0] for v in struct.iter_unpack("<H", text.encode("utf-16-le"))]
        data = list(text.encode())
        self.output(f"""
utf16 a = "{text}"
utf8 b = "{text}"
interleave(4) for u in a {{ print(u) }}
peel(2) interleave(3) for c in b {{ print(c) }}
""", "".join(f"{v}\n" for v in units + data))

    def test_alias_copy_on_write_and_managed_temporaries(self):
        self.output("""
xs = [i for i in 0..13]
ys = xs[:]
interleave(4) for x in xs {
    ys[13 - x] = 2 * x
    if x == 2 { continue }
    print(str(x) + ":", ys[13 - x])
}
print(xs, ys)
""", "".join(f"{i}: {i*2}\n" for i in range(14) if i != 2) +
     f"{list(range(14))} {list(range(26, -1, -2))}\n")

    def test_float_addition_keeps_exact_order(self):
        rng = random.Random(173712)
        for width in [24, 53]:
            ty = "float" if width == 24 else "double"
            values = [float(1 << width), 1.0, -float(1 << width), 1.0]
            xs = values * 5 + [rng.choice(values) for _ in range(57)]
            self.output(f"""
list({ty}) xs = {xs}
{ty} total = 0.0
interleave(4) for x in xs {{ total += x }}
print(total == xs.sum())
""", "true\n")

    def test_grouped_loads_precede_first_arithmetic(self):
        self.source("""
list(wrap int) xs = [1, 2, 3, 4, 5, 6, 7, 8]
wrap int total = 0
interleave(4) for x in xs { total = total * 37 + x }
print(total)
""")
        self.command("build", "--target=v1")
        if not shutil.which("objdump"):
            self.skipTest("objdump is unavailable")
        assembly = subprocess.check_output(["objdump", "-D", "-b", "binary", "-m", "i386:x86-64",
                                            "-M", "intel", self.work / "main"], text=True, timeout=5)
        pattern = r"mov(?:sxd)?\s+\w+,DWORD PTR \[(\w+)(?:\+0x([0-9a-f]+))?\]"
        operands = {}
        products = 0
        for line in assembly.splitlines():
            match = re.search(pattern, line)
            if match:
                base, offset = match.groups()
                operands.setdefault(base, []).append(int(offset or "0", 16))
            if re.search(r"\bimul\b", line):
                if products or any(offsets[-4:] == [0, 4, 8, 12] for offsets in operands.values()):
                    products += 1
                if products == 4:
                    return
                operands.clear()
            if products:
                self.assertNotIn("[rbx", line)
                self.assertNotIn("[rsp", line)
        self.fail("no four independent packed loads ahead of the multiply")

    def test_cache_format_and_lowering_reports(self):
        source = """
run(list(int) xs) {
    sum = 0
    align_loop(32) interleave(FACTOR) peel(2) for x in xs { sum += x }
    return sum
}
print(run([1,2,3,4,5,6,7,8,9,10,11,12,13]))
"""
        for count in [1, 3, 4, 8, 3]:
            self.source(source.replace("FACTOR", str(count)))
            self.command("fmt")
            self.command("fmt", "--check")
            expected = f"peel(2), interleave({count}), align_loop(32)".encode()
            self.assertIn(expected, self.command("lower").stdout)
            self.assertIn(expected, self.command("hints", "cpu").stdout)
            self.command("build", "-j", "4")
            binary = self.work / "main"
            self.assertEqual(subprocess.check_output([binary], timeout=5), b"91\n")
            warm = binary.read_bytes()
            self.command("build", "--no-cache", "-j", "1")
            self.assertEqual(warm, binary.read_bytes())

    def test_rejected_interleaving(self):
        for program, error in [
            ("interleave(0) for i in [1] { print(i) }", "factor"),
            ("interleave(1025) for i in [1] { print(i) }", "factor"),
            ("interleave(2) if true {}", "requires a loop"),
            ("interleave(2) interleave(2) while false {}", "duplicate interleave"),
            ("interleave(2) unroll(2) while false {}", "cannot be combined"),
            ("unroll(2) interleave(2) while false {}", "cannot be combined"),
            ("interleave(2) while false {}", "requires read-only iteration"),
            ("interleave(2) for s in [\"abc\"] { print(s) }", "requires read-only iteration"),
            ("xs = [1,2,3]\ninterleave(3) for x in xs { x *= 2 }", "requires read-only iteration"),
            ("xs = [1,2,3]\nys = xs\ninterleave(3) for x in xs { ys[0] = 2; print(x) }", "moved value"),
            ("interleave(2) for _ in [1,2] { print(1) }", "requires a load"),
        ]:
            with self.subTest(program=program):
                self.reject(program, error)
