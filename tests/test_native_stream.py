import os
import random
import subprocess

from support import CompilerCase


class NativeStreamingStores(CompilerCase):
    def test_integer_layouts(self):
        rng = random.Random(923968)
        for bits in (32, 64):
            for signed in (False, True):
                for wrap in ("", "wrap "):
                    ty = f"{wrap}{'' if signed else 'u'}int{bits}"
                    lo = -(1 << (bits - 1)) if signed else 0
                    hi = lo + (1 << bits) - 1
                    data = [lo, hi, 0] + [rng.randint(lo, hi) for _ in range(128)]
                    with self.subTest(ty=ty):
                        self.output(f"""
list({ty}) input = {data}
list({ty}) xs = [({ty}) 0 for i in 0..{len(data) - 1}]
unroll(4) for i in 0..{len(data) - 1} {{
    stream(xs[i], input[i])
}}
stream(xs[-1], {hi})
stream(xs[-2], {lo})
print(xs)
""", f"{data[:-2] + [lo, hi]}\n")

    def test_float_and_double_bits(self):
        for ty in ["float", "double"]:
            with self.subTest(ty=ty):
                self.output(f"""
update(list({ty}) xs, {ty} x) {{
    stream(xs[0], x)
    stream(xs[1], -0.0)
    stream(xs[2], 1.0 / x)
    stream(xs[3], x / x)
    return xs
}}
list({ty}) xs = [1.0,2.0,3.0,4.0]
ys = update(xs, 0.0)
zs = update(xs, -8.0)
print(xs, zs)
print(ys[0] == 0.0, ys[1], ys[2] > 0.0, ys[3] != ys[3])
""", "[1.0, 2.0, 3.0, 4.0] [-8.0, -0.0, -0.125, 1.0]\ntrue -0.0 true true\n")

    def test_bounds_precede_value_evaluation(self):
        source = """
marker(int i) { print(i); return i }
mutate(list(int) xs, int idx) {
    match stream(xs[marker(idx)], marker(99)) {
        panic(e) => print(e)
        err(e) => print(e)
    }
    print(xs)
}
xs = [1,2,3]
mutate(copy(xs), 0)
mutate(copy(xs), -1)
mutate(copy(xs), 3)
print(xs)
"""
        self.output(source, "0\n99\n[99, 2, 3]\n-1\nOutOfBounds\n[1, 2, 3]\n"
                            "3\nOutOfBounds\n[1, 2, 3]\n[1, 2, 3]\n")
        lowering = self.command("lower").stdout
        self.assertEqual(lowering.count(b"check OutOfBounds"), 1)
        self.assertIn(b"movnti, sfence", lowering)
        self.assertIn(b"proved OutOfBounds", lowering)
        for store in ["xs[4] = marker(88)", "stream(xs[4], marker(88))"]:
            self.source("marker(int n) { print(n); return n }\nxs = [0]\n" + store)
            failed = self.command("run", status=1)
            self.assertIn(b"OutOfBounds", failed.stderr)
            self.assertEqual(failed.stdout, b"")

    def test_contiguous_views_fields_and_ownership(self):
        source="""
struct Box { list(int) data }
struct Pair { Box left; Box right }
xs = [0,1,2,3,4,5,6]
ys = xs[:]
pair = Pair(Box(xs[1:5]), Box(copy(ys)))
stream(pair.left.data[2], 19)
stream(pair.right.data[-1], 21)
stream(ys[0], 42)
stream(ys[1], ys[0])
print(xs, ys, pair.left.data, pair.right.data)
"""
        self.reject(source.replace("copy(ys)", "ys"), "cannot mutate a dynamic collection")
        self.output(source, '[0, 1, 2, 3, 4, 5, 6] [42, 42, 2, 3, 4, 5, 6] [1, 2, 19, 4] [0, 1, 2, 3, 4, 5, 21]\n')

    def test_failed_copy_preserves_destination(self):
        self.output("""
small(list(int) xs) heap(0) {
    match copy(xs) {
        err(e) => print(e, xs)
        ok(v) => print(v)
    }
}
xs = [1,2,3]
small(xs)
print(xs)
""", "OutOfMemory [1, 2, 3]\n[1, 2, 3]\n")

    def test_stream_checks_aggregate_invariants(self):
        source = """
struct Bag { list(int) xs; invariant xs.len() > 0 && xs[0] > 0 }
bag = Bag([1, 2])
"""
        self.output(source + "stream(bag.xs[0], 3)\nprint(bag.xs)", "[3, 2]\n")
        self.fails(source + "stream(bag.xs[0], 0)", "InvariantFailed")

    def test_range_facts_end_on_mutation(self):
        self.output("""
shrink(list(int) xs, int i) {
    stream(xs[i], 44)
    print(xs.pop())
    match stream(xs[i], 0) { panic(e) => print(e) }
}
shrink([1, 2, 3], 2)
xs = [1, 2, 3]
i = 1
stream(xs[i], 99)
xs = [4]
match stream(xs[i], 0) { panic(e) => print(e, xs) }
i = 0
stream(xs[i], 9)
i = -1
match stream(xs[i], 0) { panic(e) => print(e, xs) }
""", "44\nOutOfBounds\nOutOfBounds [4]\nOutOfBounds [9]\n")

    def test_no_old_element_load_on_simple_assignment(self):
        self.output("""
writer(list(int) xs, int i) {
    xs[i] = 33
    stream(xs[i], 72)
    return xs
}
print(writer([1,2,3], 0))
""", "[72, 2, 3]\n")
        lowering = self.command("lower").stdout
        self.assertNotIn(b"indexed load", lowering)
        self.assertIn(b"indexed store", lowering)
        self.source("xs = [1,2,3]\nxs[0] += 2\nprint(xs)")
        self.assertIn(b"indexed load", self.command("lower").stdout)
        self.assertNotIn(b"movnti", self.command("build", "--asm").stdout)

    def test_backedges_and_precheck_invalidation(self):
        self.output("""
vary(list(int) xs, int i) {
    for n in 1..5 {
        match stream(xs[i], n) { panic(e) => print(n, e) }
        if n == 1 { xs = [11] }
        if n == 2 { i = 0 }
        if n == 3 { i = 2 }
        if n == 4 { xs = [22,33,44] }
    }
    print(xs)
}
vary([1,2], 1)
""", "2 OutOfBounds\n4 OutOfBounds\n[22, 33, 5]\n")
        self.reject("""
edit(list(int) xs, int i) {
    precheck (i >= 0, i < xs.len()) {
        stream(xs[i], 2)
        _ = xs.pop()
        stream(xs[i], 3)
    }
}
edit([1,2,3], int.parse(read_line(stdin)))
""", "invalidated")

    def test_pins_incremental_and_baseline(self):
        program = """
writer(list(uint64) xs, int n) {
    arg0 int i = n
    saved0 uint64 x = 18446744073709551615
    saved1 uint64 y = x - 7
    temp0 uint64 z = x - 19
    stream(xs[i], x)
    stream(xs[-1], z)
    return xs[i] - y + (uint64) i
}
main() { print(writer([1, 2, 3], 1)) }
"""
        self.source(program)
        code = self.command("build", "--asm", "--target=v1").stdout.decode()
        self.assertRegex(code, r"movnti qword \[rdx\+rcx\*8\+8\], rbx")
        self.assertRegex(code, r"movnti qword \[rdx\+rcx\*8\+8\], r10")
        self.assertRegex(code, r"movnti qword [^\n]+\n[^\n]+sfence")
        self.assertNotIn("cpuid", code)
        self.assertIn("<rt_stream_bits>", code)
        self.source("\n" + program)
        log = self.command("build", "--timings", "--target=v1", "-j", "4").stderr
        self.assertRegex(log, rb"reused syntax 2 +checked 2")
        image = self.work / "main"
        binary = image.read_bytes()
        self.assertEqual(subprocess.check_output([image], timeout=5), b"8\n")
        if os.getenv("QS_QEMU"):
            self.assertEqual(subprocess.check_output(
                [os.environ["QS_QEMU"], "-cpu", "qemu64", image], timeout=5
            ), b"8\n")
        self.command("build", "--target=v1", "--no-cache", "-j", "1")
        self.assertEqual(binary, image.read_bytes())

    def test_invalid_streams(self):
        for body, message in [
            ("stream()", "indexed destination"),
            ("xs = [1]; stream(xs, 0)", "indexed destination"),
            ("xs = [1]; stream(xs[0], 1, 2)", "indexed destination"),
            ("stream([1][0], 3)", "named assignment"),
            ("let xs = [1]; stream(xs[0], 3)", "immutable"),
            ("xs = [1]; stream(xs[0], xs.pop())", "while borrowed"),
            ("xs = [1]; stream(xs[0], true)", "int"),
            ("xs = [1]; stream(xs[-0], 1)", "negative zero"),
            ("xs = [1]; stream(xs[0.0], 1)", "checked integer"),
            ("xs = [true]; stream(xs[0], false)", "32-bit"),
            ('xs = "abc"; stream(xs[0], 2)', "32-bit"),
            ('xs = ["abc"]; stream(xs[0], "b")', "32-bit"),
            ("list(int16) xs = [1]; stream(xs[0], 3)", "32-bit"),
            ("list(uint8) xs = [1]; stream(xs[0], 3)", "32-bit"),
        ]:
            with self.subTest(body=body):
                self.reject(body, message)
