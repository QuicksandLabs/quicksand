import os
import random
import shutil
import struct
import subprocess

from support import CompilerCase


def split_sum(xs, count, ty):
    def cast(x):
        return struct.unpack("f", struct.pack("f", x))[0] if ty == "float" else x

    lanes = [0.0] * count
    for i, x in enumerate(xs):
        lanes[i % count] = cast(lanes[i % count] + cast(x))
    total = lanes[0]
    for x in lanes[1:]:
        total = cast(total + x)
    return total


class NativeSplit(CompilerCase):
    def test_checked_prefix_and_partial_overflow(self):
        for width in [8, 16, 32, 64]:
            for unsigned in [False, True]:
                ty = f"{'u' if unsigned else ''}int{width}"
                lo = 0 if unsigned else -(1 << (width - 1))
                hi = lo + (1 << width) - 1
                source = []
                expected = []
                for count in [1, 2, 3, 4, 7, 8, 16]:
                    name = f"total_{count}"
                    source.append(f"""
{name}(list({ty}) xs) {{
    match sum(xs, split {count}) {{
        ok(v) => print(v)
        panic(p) => print(p)
    }}
}}
""")
                    cases = [[], [lo], [hi], [hi - 1, 1, 0, 1], [hi, 1], [hi, hi, 1]]
                    if not unsigned:
                        cases += [[hi, 1, -1], [lo, -1, 1], [hi, -hi] * 9, [lo, hi, 1] * 3]
                        if count > 1:
                            cases += [([hi, -hi] + [0] * (count - 2)) * 3, [lo, hi] + [0] * count]
                    for xs in cases:
                        source.append(f"{name}({xs})")
                        total = 0
                        for x in xs:
                            total += x
                            if total < lo or total > hi:
                                expected.append("IntegerOverflow")
                                break
                        else:
                            expected.append(str(total))
                with self.subTest(ty=ty):
                    self.output("\n".join(source), "\n".join(expected) + "\n")

    def test_wrapping_contiguous_and_empty_slices(self):
        rng = random.Random(448301)
        for width in [8, 16, 32, 64]:
            for unsigned in [False, True]:
                ty = f"wrap {'u' if unsigned else ''}int{width}"
                lo = 0 if unsigned else -(1 << (width - 1))
                hi = lo + (1 << width) - 1
                xs = [lo, hi, 1, 0] + [rng.randint(lo, hi) for _ in range(140)]
                source = [f"list({ty}) xs = {xs}"]
                expected = []
                for count in [1, 2, 3, 4, 5, 7, 8, 15, 16]:
                    for suffix, items in [("", xs), ("[-3:]", xs[-3:]), ("[3:21]", xs[3:21]),
                                          ("[:-7]", xs[:-7]), ("[1:1]", []), ("[:1]", xs[:1])]:
                        source.append(f"print(xs{suffix}.sum(split({count})))")
                        expected.append(str((sum(items) - lo) % (1 << width) + lo))
                with self.subTest(ty=ty):
                    self.output("\n".join(source), "\n".join(expected) + "\n")

    def test_float_reassociation_order_and_precision(self):
        rng = random.Random(213034)
        for ty, large in [("float", 16777216.0), ("double", 9007199254740992.0)]:
            xs = [large, 1.0, -large, 1.0] * 2
            xs += [rng.choice([large, -large, 1.0, -1.0, 0.25, 3.125, -2.5]) for _ in range(35)]
            lines = [f"list({ty}) xs = {xs}"]
            total = 0
            for count in range(1, 17):
                for suffix, items in [("", xs), ("[:4]", xs[:4]), ("[:8]", xs[:8]),
                                      ("[-5:]", xs[-5:]), ("[3:]", xs[3:]),
                                      ("[2:2]", []), ("[2:3]", xs[2:3])]:
                    expected = split_sum(items, count, ty)
                    if count % 2:
                        call = f"sum(xs{suffix}, split {count}, reassociate)"
                    else:
                        call = f"xs{suffix}.sum(split({count}), reassociate)"
                    lines.append(f"print({call} == ({ty}) {expected})")
                    total += 1
            lines.append("print(sum(xs[:4]), xs[:4].sum(), sum(xs[:4], split 2, reassociate))")
            expected = "true\n" * total + "1.0 1.0 2.0\n"
            with self.subTest(ty=ty):
                self.source("\n".join(lines))
                for target in ["v1", "v2", "v3"]:
                    self.assertEqual(self.command("run", f"--target={target}").stdout.decode(), expected)

    def test_comptime_selection_formatting_and_cache(self):
        self.source("""
let LANES = 4
let xs = [9007199254740992.0, 1.0, -9007199254740992.0, 1.0]
print(sum(xs,split 4,reassociate),xs.sum(split(floordiv(target.vector.bytes,8)),reassociate))
print(xs.sum(split(LANES), reassociate), [1,2,3].sum(split(2+2)))
""")
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertIn("split 4, reassociate", self.path.read_text())
        lower = self.command("lower").stdout
        self.assertIn(b"sum double, split(4), reassociate", lower)
        self.assertIn(b"sum int, split(4)", lower)
        for target in ["v1", "v3", "v1", "v3"]:
            opt = f"--target={target}"
            self.command("build", opt, "-j", "3")
            binary = self.work / "main"
            warm = binary.read_bytes()
            expected = b"1.0 2.0\n1.0 6\n" if target == "v1" else b"1.0 1.0\n1.0 6\n"
            self.assertEqual(subprocess.check_output([binary], timeout=5), expected)
            self.command("build", opt, "--no-cache", "-j", "1")
            self.assertEqual(warm, binary.read_bytes())

    def test_sum_shadowing_and_argument_order(self):
        self.output("""
sum(int x, int y) { return x * y }
make() { print("made"); return [1, 2, 3] }
print(sum(6, 7), make().sum(split 4))
""", "made\n42 6\n")

    def test_invalid_directives(self):
        for source, error in [
            ("print(sum())", "requires a list"),
            ("print(sum(3, split 4))", "requires a list"),
            ("print(sum([true], split 4))", "cannot compute sum"),
            ("print([1].sum(split(0)))", "constant integer"),
            ("print([1].sum(split(-1)))", "constant integer"),
            ("print([1].sum(split(17)))", "constant integer"),
            ("print([1].sum(split(4.0)))", "constant integer"),
            ("print([1].sum(split(true)))", "constant integer"),
            ("print([1].sum(split(2, 4)))", "sum accepts"),
            ("print([1].min(split(4)))", "min takes only key"),
            ("print(sum([1], split 4, split(2)))", "duplicate split"),
            ("print(sum([1.0], split 4))", "requires reassociate"),
            ("print([1.0].sum(split(1)))", "requires reassociate"),
            ("print([1.0].sum(reassociate))", "requires split"),
            ("print([1.0].sum(split 4, reassociate, reassociate))", "duplicate reassociate"),
            ("f(int n) { return [1].sum(split(n)) }\nprint(f(3))", "constant expression"),
            ("print([1].sum(split(floordiv(5, 0))))", "DivisionByZero"),
            ("sum(int n) { return n }\nprint(sum(split 4))", "built-in sum"),
        ]:
            with self.subTest(source=source):
                self.reject(source, error)

    def test_split_reductions_from_aggregate_list_fields(self):
        self.source("""
struct Bag { list(int8) xs; list(wrap int8) ys; list(double) zs }
noinline amount(Bag b) { return sum(b.xs, split 4) }
noinline wrapsum(Bag b) { return sum(b.ys, split 7) }
noinline real(Bag b) { return sum(b.zs, split 4, reassociate) }
noinline work(int8 n) {
    b=Bag([n,10],[(wrap int8)n,(wrap int8)10],[1.25,-2.5])
    match amount(b) { ok(v)=>print(v) panic(e)=>print(e) }
    print(wrapsum(b),real(b))
}
work(4)
work(120)
""")
        expected=b"14\n14 -1.25\nIntegerOverflow\n-126 -1.25\n"
        for target in ("v1","v2","v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run","--target="+target).stdout,expected)
                listing=self.command("build","--target="+target,"--asm","--no-cache").stdout
                for helper in (b"rt_split4_i8",b"rt_split4_f64",b"rt_split_wrap8"):
                    self.assertIn(b"<"+helper+b">",listing)

    def test_split_does_not_require_an_isa_probe(self):
        self.source("""
go(list(wrap int) xs) { print(sum(xs, split 4), xs.sum(split(7))) }
go([(wrap int) i for i in 0..256])
""")
        self.command("build")
        binary = self.work / "main"
        self.assertNotIn(b"UnsupportedCpu", binary.read_bytes())
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("qemu-x86_64 is unavailable")
        self.assertEqual(subprocess.check_output([emulator, "-cpu", "qemu64", binary], timeout=5),
                         b"32896 32896\n")
