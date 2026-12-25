import re
import struct
import subprocess

from support import CompilerCase


class NativeDirectives(CompilerCase):
    def test_loop_addresses_and_incremental_reuse(self):
        program = """kernel(int n, wrap int x) {
    align_loop(ALIGNMENT) for i in 1..n {
        if unlikely i == 123 { break }
        x = x * 1664525 + 1013904223
    }
    return x
}
main() { print(kernel(10, 5)) }
"""
        for alignment in [16, 32, 64]:
            with self.subTest(alignment=alignment):
                code = program.replace("ALIGNMENT", str(alignment))
                self.source(code)
                self.command("build", "-j", "1")
                self.source("\n" + code)
                log = self.command("build", "--timings", "-j", "4").stderr
                self.assertIn(b"reused syntax 2   checked 2", log)
                image = self.work / "main"
                first = image.read_bytes()
                self.assertEqual(subprocess.check_output([image], timeout=5), b"-562468857\n")
                self.command("build", "--no-cache", "-j", "1")
                self.assertEqual(first, image.read_bytes())
                body = first.index(struct.pack("<I", 1664525))
                branch = first.index(b"\x0f\x8e", body, body + 64)
                target = branch + 6 + struct.unpack_from("<i", first, branch + 2)[0]
                self.assertLess(target, body)
                self.assertGreater(target, body - 96)
                self.assertEqual(target % alignment, 0)
                report = self.command("lower").stdout
                self.assertIn(f"align_loop({alignment})".encode(), report)
                self.assertIn(b"cmp, jcc unlikely", report)

    def test_automatic_alignment_of_tight_full_runtime_loops(self):
        source = """
STYLE kernel(int n, wrap int x) heap(0, static) {
    ALIGN for i in 1..n { x = x * 1664525 + 1013904223 }
    return x
}
print(kernel(10, 5))
"""
        for style, align, expected in (("", "", 32), ("", "align_loop(64)", 64),
                                       ("opt(size)", "", None), ("opt(size)", "align_loop(64)", 64)):
            with self.subTest(style=style, align=align):
                self.source(source.replace("STYLE", style).replace("ALIGN", align))
                assembly = self.command("build", "--asm").stdout
                kernel = assembly.split(b"kernel:\n", 1)[1].split(b"_start:\n", 1)[0]
                target = re.search(rb"jle 0x([0-9a-f]+)", kernel)
                self.assertIsNotNone(target)
                if expected:
                    self.assertEqual(int(target[1], 16) % expected, 0)
                elif not align:
                    self.assertNotIn(b"nop ", kernel)
                self.assertEqual(self.command("run").stdout, b"-562468857\n")
                first = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j4")
                self.assertEqual((self.work / "main").read_bytes(), first)

    def test_branch_placement(self):
        program = """choose_value(int n) {
    if HINT n == 4 {
        print(0x0cbadbad)
    } else {
        print(0x0bcdef91)
    }
    print(0x0f0abbad)
}
choose_value(4)
choose_value(1)
"""
        for hint, first in [("likely", True), ("unlikely", False), ("likely(0.9)", True),
                            ("unlikely(0.01)", False), ("likely(0)", False), ("unlikely(1)", True)]:
            with self.subTest(hint=hint):
                self.source(program.replace("HINT", hint))
                self.command("build")
                image = (self.work / "main").read_bytes()
                yes, no, after = [image.index(struct.pack("<I", code))
                                  for code in [0x0cbadbad, 0x0bcdef91, 0x0f0abbad]]
                self.assertLess(yes if first else no, after)
                self.assertGreater(no if first else yes, after)
                self.assertEqual(self.command("run").stdout, (
                    f"{0x0cbadbad}\n{0x0f0abbad}\n{0x0bcdef91}\n{0x0f0abbad}\n"
                ).encode())

    def test_nested_loops_and_outcomes(self):
        self.output("""
total = 0
values = [3, 4, 5, 6, 7]
align_loop(32) for x in values[:] {
    if unlikely x == 5 { continue }
    align_loop(64) for (i = 0; i < 6; i++) {
        likely if i < x {
            if unlikely i == 1 { continue }
            total += i
        } else { break }
    }
}
align_loop(16) while total > 0 {
    if unlikely total < 10 { break }
    total -= 10
}
print(total)
match values[-6] {
    likely ok(v) => print(v)
    unlikely panic(p) => {
        if likely p == "OutOfBounds" { print("caught") }
        else { print("unexpected") }
    }
}
""", "5\ncaught\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_move_view_packed>",listing)

    def test_match_keeps_source_order_and_guard_effects(self):
        self.output("""
probe(int n) {
    print(n)
    return n % 2 == 0
}
choose_value(int n) {
    match n {
        unlikely 0 | 1 if probe(n) => print(100)
        likely(0.9) _ if probe(n + 1) => print(200)
        _ => print(300)
    }
    return match floordiv(60, n) {
        likely ok(v) => v
        unlikely panic(_) => -2
    }
}
for n in 0..2 { print(choose_value(n)) }
""", "0\n100\n-2\n1\n2\n200\n60\n3\n300\n30\n")

    def test_comparison_branches(self):
        pairs = [(0, 0), (5, 9), (20, 1), (-11, 8), (-7, -2), (-(2**63), 2**63 - 1)]
        tests = ["==", "!=", "<", "<=", ">", ">="]
        code = ["branches(int64 a, int64 b) {"]
        for hint in ["likely", "unlikely"]:
            for op in tests:
                code.append(f"if {hint} a {op} b {{ print(1) }} else {{ print(0) }}")
        code.append("}")
        output = []
        for a, b in pairs:
            code.append(f"branches({a}, {b})")
            output.extend("1" if test else "0" for test in [a == b, a != b, a < b, a <= b, a > b, a >= b] * 2)
        code += ["z = 0.0", "nan = z / z", "if likely nan < z { print(1) } else { print(0) }",
                 "if unlikely nan != z { print(1) }", "if true == false { print(2) }"]
        self.output("\n".join(code), "\n".join(output) + "\n0\n1\n")

    def test_prefetch_locality_and_bounds(self):
        self.output("""
index() { print("index"); return 1 }
xs = [1, 3, 7, 9]
prefetch(xs[1], 0)
prefetch(xs[-1], 1)
prefetch(xs[2], 2)
prefetch(xs)
prefetch("abc"[0])
ys = xs[:]
prefetch(ys[index()], locality = 3)
empty = ""
prefetch(empty)
items = ["a", "b"]
prefetch(items[-2])
match prefetch(xs[10]) { panic(p) => print(p) }
match prefetch(ys[-5]) { panic(p) => print(p) }
print(xs, ys, items[0])
""", 'index\nOutOfBounds\nOutOfBounds\n[1, 3, 7, 9] [1, 3, 7, 9] a\n')
        report = self.command("lower").stdout
        for instruction in [b"prefetchnta", b"prefetcht2", b"prefetcht1", b"prefetcht0"]:
            self.assertIn(instruction, report)
        self.command("build", "--target=v1")
        image = (self.work / "main").read_bytes()
        for hint in [0, 1, 2, 3]:
            self.assertIn(bytes([0x0f, 0x18, 0x44 | (hint << 3), 0x8a, 8]), image)
        self.assertIn(bytes([0x0f, 0x18, 0x4a, 8]), image)
        self.assertNotIn(bytes([0x48, 0x6b, 0xc9, 0xfc]), image)
        self.assertIn(bytes([0x0f, 0x18, 0x4c, 0x8a, 8]), image)
        self.assertIn(bytes([0x0f, 0x18, 0x0c, 0x0a]), image)
        self.fails("list(int) xs = []\nprefetch(xs[0])", "OutOfBounds")

    def test_comparison_refinement_on_both_edges(self):
        self.source("""
lower_half(int n) {
    if unlikely n < 17 { return n + 10 }
    if likely n != 0 { return floordiv(10, n) }
    return n
}
increment(int n) {
    if likely n >= 2147483647 { return n - 1 }
    return n + 1
}
n = int.parse(read_line(stdin))
print(lower_half(n), increment(n))
""")
        report = self.command("lower").stdout
        self.assertIn(b"proved DivisionByZero", report)
        self.assertGreaterEqual(report.count(b"proved IntegerOverflow"), 3)
        for n in [-(2**31), -5, -1, 0, 1, 16, 17, 2**31 - 1]:
            result = self.command("run", stdin=f"{n}\n".encode()).stdout
            self.assertEqual(result, f"{n + 10 if n < 17 else 10 // n} {n - 1 if n == 2**31 - 1 else n + 1}\n".encode())

    def test_loaded_branch_hints(self):
        self.source("""xs = [1, 2, 3]
for x in xs {
    if x > 2 { print(x) }
    if likely x > 1 { print(x) }
}
for i in 0..2 {
    if i == 1 { print(i) }
    odd = (xs[i] & 1) == 1
    if odd { print(i) }
}
if xs[0] > 0 { print(1) }
""")
        listing = self.command("hints", "cpu").stdout
        self.assertEqual(listing.count(b"Loop branch depends on loaded data"), 2)
        self.assertIn(b"line 3  Loop branch", listing)
        self.assertIn(b"line 9  Loop branch", listing)
        self.assertIn(b"Consider select", listing)

    def test_invalid_hints(self):
        self.reject("align_loop(24) for i in 1..2 { print(i) }", "16, 32 or 64")
        self.reject("align_loop(16) if true {}", "requires a loop")
        self.reject("if likely(1.01) true {}", "branch probability")
        self.reject("if unlikely(-0.1) false {}", "branch probability")
        self.reject("prefetch()", "optional locality")
        self.reject("prefetch(1)", "list or string")
        self.reject('prefetch("x", -1)', "constant integer")
        self.reject('prefetch("x", 4)', "constant integer")
        self.reject('prefetch("x", 1.0)', "constant integer")
        self.reject('f(int x) { prefetch("x", x) }\nf(3)', "constant integer")
