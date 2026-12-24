import os
import re
import shutil
import struct
import subprocess

from support import CompilerCase, ROOT


PROGRAM = """section .kernels exec align=64 {
    opt(size) first(int n) { return n + 1 }
    second(int n) { return first(n) * 2 }
}
section .math.fast exec align=8192 {
    third(int n) { return second(n) + 2 }
}
section .kernels {
    fourth(int n) { return third(n) - 1 }
}
cold rare(int n) { return n - 1 }
ordinary(int n) { return n + 2 }
hot urgent(int n) { return n - 1 }
hot nested(int n) { return urgent(n) + 2 }
normal(int n) { return nested(n) + ordinary(n) }
print(fourth(9), normal(12), rare(7), urgent(10))
"""


def sections(raw):
    directory, = struct.unpack_from("<Q", raw, 40)
    width, count, index = struct.unpack_from("<HHH", raw, 58)
    records = [struct.unpack_from("<IIQQQQIIQQ", raw, directory + i * width) for i in range(count)]
    base = records[index][4]
    return {raw[base + row[0]:].split(b"\0", 1)[0].decode(): row for row in records[1:]}


def addresses(listing):
    return {name.decode(): int(start, 16) for name, start in re.findall(rb"^(\w+):\n([0-9a-f]+) ", listing, re.M)}


class CodePlacement(CompilerCase):
    def layout(self, path="main", *options):
        report = self.command("build", "--layout", "-o", path, *options).stdout.decode()
        file = self.work / path
        data = file.read_bytes()
        offset = 0
        for line in report.splitlines()[1:]:
            fields = line.split(None, 4)
            self.assertEqual(len(fields), 5, line)
            start, address, size, _, detail = fields
            self.assertEqual(int(start, 16), offset)
            if address != "--------":
                self.assertGreaterEqual(int(address, 16), 0)
            offset += int(size)
            if detail.startswith("alignment gap"):
                self.assertFalse(any(data[int(start, 16):offset]))
        self.assertEqual(offset, len(data))
        self.command("build", "--no-cache", "-o", path, *options)
        self.assertEqual(file.read_bytes(), data)
        return report

    def test_explicit_executable_layout_permissions_and_order(self):
        self.source(PROGRAM)
        listing = self.command("build", "--asm").stdout
        file = self.work / "main"
        raw = file.read_bytes()
        self.assertEqual(subprocess.check_output([file], timeout=5), b"21 27 6 9\n")
        self.assertEqual(struct.unpack_from("<Q", raw, 112)[0], 8192)
        entries = sections(raw)
        self.assertEqual(list(entries), [".kernels", ".math.fast", ".text", ".rodata", ".shstrtab"])
        table = addresses(listing)
        start = 64 + 56 * struct.unpack_from("<H", raw, 56)[0]
        for name, align, labels in [(".kernels", 64, ("first", "second", "fourth")),
                                    (".math.fast", 8192, ("third",))]:
            _, kind, flags, address, offset, size, _, _, alignment, _ = entries[name]
            self.assertEqual((kind, flags, address, alignment), (1, 6, offset, align))
            self.assertEqual(offset % align, 0)
            self.assertEqual(table[labels[0]], offset)
            self.assertFalse(any(raw[start:offset]))
            values = [table[x] for x in labels]
            self.assertEqual(sorted(values), values)
            start = offset + size
            self.assertLess(values[-1], start)
        self.assertEqual(start, entries[".text"][4])
        self.assertEqual(entries[".rodata"][2], 2)
        self.assertEqual(entries[".shstrtab"][2], 0)
        self.assertEqual(entries[".shstrtab"][1], 3)
        self.assertIn(b"call 0xc0 <first>", listing)
        self.assertEqual(raw, b"".join(bytes.fromhex(r.decode()) for r in
                                      re.findall(rb"^[0-9a-f]{8}  ([0-9a-f]+) ", listing, re.M)))
        if shutil.which("readelf"):
            view = subprocess.run(["readelf", "-WSl", file], check=True, capture_output=True, timeout=5)
            self.assertEqual(view.stderr, b"")
            self.assertIn(b".math.fast", view.stdout)
        if "QS_IMAGE_TEST" in os.environ:
            subprocess.run([os.environ["QS_IMAGE_TEST"], file], timeout=20, check=True)

    def test_hot_clustering_cold_tail_and_no_cross_folding(self):
        self.source(PROGRAM)
        table = addresses(self.command("build", "--asm").stdout)
        self.assertEqual(list(table)[:10], ["first", "second", "fourth", "third", "main", "urgent",
                                           "normal", "nested", "ordinary", "rare"])
        self.assertLess(table["urgent"], table["rare"])
        lowered = self.command("lower").stdout
        self.assertIn(b"line 2  section .kernels exec align=64, opt(size)", lowered)
        self.assertIn(b"line 11  cold", lowered)
        self.assertIn(b"line 13  hot", lowered)
        report = self.command("hints", "size").stdout.decode()
        self.assertIn("Section .math.fast   offset 0x2000", report)
        self.assertRegex(report, r"rare\(int\) -> int   cold")
        parts = re.findall(r"\d+", " ".join(report.splitlines()[1:3]))
        self.assertEqual(sum(map(int, parts[:-1])), (self.work / "main").stat().st_size)
        self.source(PROGRAM.replace("cold rare", "opt(size) hot rare"))
        self.assertIn(b"code placement  cold -> hot, opt(size)", self.command("build", "--diff").stdout)

    def test_uncalled_declared_copies_are_not_emitted(self):
        self.source("""noinline sliced(str text) { print(text, text.len()) }
noinline either(str text) { print(text.len()) }
noinline helper(str text) { print(text) }
noinline never(str text) { helper(text) }
run(int n) {
    value = "x" + str(n) + "y"
    sliced(value[1:3])
    either(value[1:])
    either(value)
    helper(value[:2])
}
run(42)
""")
        report = self.layout()
        for name, copies in (("sliced", 1), ("either", 2), ("never", 1), ("helper", 2)):
            self.assertEqual(len(re.findall(rf"\.text\s+{name}\s", report)), copies, name)
        self.assertEqual(self.command("run").stdout, b"42 2\n3\n4\nx4\n")
        solved = self.command("lower", "--inference-all").stdout.decode()
        for copy in ("sliced(str)", "sliced(str_view)", "never(str)", "helper(str)", "helper(str_view)"):
            self.assertEqual(solved.count(f"\t{copy}\t"), 1, copy)

    def test_layout_accounts_for_each_byte_and_source(self):
        self.source(PROGRAM)
        report = self.layout()
        self.assertRegex(report, r"\.kernels\s+first\s+.+main.q:2\n")
        self.assertRegex(report, r"00002000  00002000\s+\d+\s+\.math.fast\s+third\s+.+main.q:6\n")
        self.assertIn("section headers", report)
        self.assertIn("alignment gap", report)
        self.assertIn("runtime", self.layout_for((ROOT / "tests/perf/vector.q").read_text()))
        self.assertIn("output and error", self.layout_for('print("hello")'))
        self.assertIn("profile", self.layout_for("int main() { return 0 }"))
        self.assertIn(".bss", self.layout_for_library("archive", "a"))
        self.assertIn(".dynamic", self.layout_for_library("shared", "so"))

    def layout_for(self, source):
        self.source(source)
        return self.layout()

    def layout_for_library(self, mode, extension):
        self.source("int pick() target(v3, default) { return 1 if cpu.here.page.size == 4096 else 0 }")
        report = self.layout("libtest." + extension, "--lib", mode, "main.q")
        self.assertIn("export.pick", report)
        self.assertIn("memory only", report)
        return report

    def test_runtime_and_user_section_name_collisions(self):
        program = """section .text exec { hello(str who) { return "Hello " + who } }
section .rodata exec align=1KiB { twice(x) { return x+x } }
section .text.more exec {}
print(hello("world"), twice(2), twice(2.5))
"""
        self.output(program, "Hello world 4 5.0\n")
        report = self.layout()
        self.assertIn(".text.0", report)
        self.assertIn(".rodata.0", report)
        raw = (self.work / "main").read_bytes()
        entries = sections(raw)
        self.assertEqual(entries[".text.more"][5], 0)
        self.assertGreater(entries[".rodata.0"][3], entries[".text.0"][3])
        self.assertEqual(entries[".rodata"][4] % 1024, 0)
        self.assertEqual(struct.unpack_from("<H", raw, 56)[0], 3)
        self.assertEqual(struct.unpack_from("<Q", raw, 136)[0], entries[".rodata.0"][3])
        self.assertIn(b"bytes match", self.command("verify", "main", "--file", "main.q", status=1).stderr)
        if "QS_IMAGE_TEST" in os.environ:
            subprocess.run([os.environ["QS_IMAGE_TEST"], self.work / "main"], timeout=20, check=True)

    def test_imports_shared_section_alignment_and_generic_order(self):
        imported = self.work / "aux.q"
        imported.write_text("section .app exec align=32 { copyx(x) { return x } }")
        self.source("""#import "aux.q" as helper
section .app { plus(int n) { return n+2 } }
section .unused exec {}
print(plus(11), helper.copyx(7), helper.copyx("nine"))
""")
        report = self.layout()
        self.assertEqual(report.count(".app"), 3)
        self.assertRegex(report, r"\.app\s+copyx\s+.+aux.q:1\n")
        self.assertLess(report.rindex(".app"), report.index(".unused"))
        self.assertEqual(sections((self.work / "main").read_bytes())[".unused"][5], 0)
        self.assertEqual(self.command("run").stdout, b"13 7 nine\n")
        imported.write_text("section .app exec align=64 { copyx(x) { return x } }")
        self.path.write_text(self.path.read_text().replace(".app {", ".app align=32 {"))
        self.assertIn(b"alignment conflicts", self.command("build", status=1).stderr)

    def test_format_reuse_and_parallel_reproducibility(self):
        self.source(PROGRAM)
        self.command("fmt")
        self.command("fmt", "--check")
        formatted = self.path.read_text()
        self.assertIn("section .math.fast exec align = 8192", formatted)
        self.assertIn("opt(size) first(", formatted)
        self.command("build", "-j1")
        original = (self.work / "main").read_bytes()
        self.assertIn(b"cache hit", self.command("build", "-j4", "--timings").stderr)
        self.assertEqual(original, (self.work / "main").read_bytes())
        for change in [("8192", "256"), ("cold rare", "hot rare"), ("opt(size) first", "first")]:
            self.source(formatted.replace(*change))
            hot = self.command("build", "--asm", "-j4", "--timings")
            self.assertRegex(hot.stderr, rb"encoded [1-9]")
            image = (self.work / "main").read_bytes()
            self.assertEqual(self.command("build", "--asm", "-j1", "--no-cache").stdout, hot.stdout)
            self.assertEqual(image, (self.work / "main").read_bytes())
            self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), b"21 27 6 9\n")
        self.source(formatted)
        self.command("build", "-j4", "--no-cache")
        self.assertEqual(original, (self.work / "main").read_bytes())

    def test_recursive_caller_and_lexical_limits(self):
        source = """cold tiny() stack(1) {return 99}
hot int panic(RecursionLimitExceeded | IntegerOverflow) down(int n) recursion(3) {
    if n == 0 {return 0}
    return down(n - 1)
}
ordinary() {return 2}
other() stack(LIMIT) {return ordinary()}
empty() {return [1, 2]}
bounded() heap(0) {return empty()}
print(down(2))
match down(3) { panic(e) => print(e) }
match tiny() { panic(e) => print(e) }
match other() { panic(e) => print(e) }
match bounded() { err(e) => print(e) }
print(ordinary(), empty())
"""
        self.source(source.replace("LIMIT", "4096"))
        report = self.command("stack").stdout.decode()
        sizes = {name: int(n) for name, n in re.findall(r"(?m)^(\w+): frame (\d+) bytes", report)}
        limit = sizes["other"] + sizes["ordinary"] - 1
        self.output(source.replace("LIMIT", str(limit)),
                    "0\nRecursionLimitExceeded\nStackOverflow\nStackOverflow\nOutOfMemory\n2 [1, 2]\n")
        listing = self.command("build", "--asm").stdout
        labels = addresses(listing)
        self.assertIn("rt_reserve_default", labels)
        self.assertIn("rt_reserve", labels)
        self.assertLess(labels["main"], labels["down"])
        self.assertLess(labels["ordinary"], labels["tiny"])
        self.source("values() {return [1, 2]}\nprint(values())")
        labels = addresses(self.command("build", "--asm").stdout)
        self.assertIn("rt_reserve_default", labels)
        self.assertNotIn("rt_reserve", labels)

    def test_profile_variants_and_unreachable_guard(self):
        self.source("""section .ops exec align=64 {
    bits(int n) target(v4,v3,v2,default) { return popcount(n) }
    dead(int n) { return lzcnt(n) }
}
hot use(int n) { if n < 0 { return dead(n) }; return bits(n) }
print(use(15))
""")
        static = self.command("build", "--asm", "--target=v4").stdout
        self.assertEqual(static.count(b"\nbits:\n"), 1)
        self.assertNotIn(b"_resolve_cpu:", static)
        self.assertIn(b"Required extensions above x86-64-v1   POPCNT",
                      self.command("hints", "cpu", "--target=v4").stdout)
        listing = self.command("build", "--asm").stdout
        self.assertEqual(listing.count(b"\nbits:\n"), 2)
        self.assertIn(b"bits   4 instances   2 retained", self.command("hints", "size").stdout)
        self.assertIn(b"_resolve_cpu:", listing)
        hints = self.command("hints", "cpu").stdout
        self.assertIn(b"Required extensions above x86-64-v1   none", hints)
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), b"4\n")
        qemu = os.getenv("QS_QEMU") or shutil.which("qemu-x86_64")
        if qemu:
            result = subprocess.check_output([qemu, "-cpu", "qemu64", self.work / "main"], timeout=5)
            self.assertEqual(result, b"4\n")

    def test_opt_size_compact_immediates_and_register_preservation(self):
        source = """STYLE body(int x, uint64 y) {
    ebx int a = x
    r8d int b = x + 2
    r12d int c = x - 3
    print(a + 34567, b, c, isqrt(y), saturating_sub(y, 1))
    print(1, 2, 3, 4, 5, -7, -8, 0)
    return a + b + c
}
print(body(2, 0))
print(body(7, 18446744073709551615))
"""
        self.source(source.replace("STYLE", ""))
        baseline = self.command("run").stdout
        self.command("build")
        size = (self.work / "main").stat().st_size
        self.source(source.replace("STYLE", "opt(size)"))
        asm = self.command("build", "--asm").stdout
        self.assertLess((self.work / "main").stat().st_size, size)
        self.assertIn(b" 6af9 ", asm)
        self.assertEqual(self.command("run").stdout, baseline)
        self.assertIn(b"4294967295 18446744073709551614", baseline)
        self.assertIn(b"0 0\n", baseline)
        self.assertIn(b"encoding(short)", self.command("lower").stdout)

    def test_names_are_contextual_and_plain_images_have_no_directory(self):
        source = """hot(int n) { return n + 1 }
cold(int n) { return hot(n) + 1 }
section(int n) { return cold(n) + 1 }
opt(int n) { return section(n) + 1 }
earlier(int n) opt(size) hot { return opt(n) }
later(int n) cold { return earlier(n) }
print(later(1))"""
        self.output(source, "5\n")
        self.command("build")
        raw = (self.work / "main").read_bytes()
        self.assertEqual(struct.unpack_from("<Q", raw, 40)[0], 0)
        self.assertEqual(struct.unpack_from("<HHH", raw, 58), (0, 0, 0))
        self.output("opt(int n) { print(n) }\nopt(3)\nprint(4)", "3\n4\n")

    def test_zero_argument_frames_and_thread_entry(self):
        source = """section .workers exec align=32 {
    opt(size)
    f() {
        ebx int n = 1
        xs = [2, 3, 4]
        dispatch(v3,default) { xs.append(popcount(n)) }
        return xs[n], xs
    }
    g() { return 1 }
}
for i in 1..20 {
    t = thread.start(f, stack = 64KiB)
    n, xs = join(t)
    print(n, xs, g())
}
"""
        self.output(source, "3 [2, 3, 4, 1] 1\n" * 20)
        asm = self.command("build", "--asm").stdout
        self.assertNotIn(b"\nrt_enter:\n", asm)
        self.assertIn(b"rep stosq", asm)
        light = asm.split(b"\ng:\n")[1].split(b":\n")[0]
        self.assertIn(b"<rt_stack_probe>", light)
        self.assertNotIn(b"movups", light)
        self.assertIn("rt_thread_start", self.layout())

    def test_repeated_inlining_size_hints(self):
        source = """inline step(int x){ return x+1 }
s = 0
unroll(4) for i in 1..100 { s += step(i) }
print(s)
"""
        self.output(source, "5150\n")
        self.assertIn(b"4 inline copies. Try noinline", self.command("hints", "size").stdout)
        self.source(source.replace("inline step", "noinline step"))
        self.assertNotIn(b"inline copies", self.command("hints", "size").stdout)

    def test_rejected_placements(self):
        for text, message in [
            ("cold hot f() {}", "conflicting hot"),
            ("hot f() cold {}", "conflicting hot"),
            ("opt(size) f() opt(size) {}", "duplicate opt"),
            ("opt(speed) f() {}", "expected opt(size)"),
            ("section word exec {}", "expected '.'"),
            ("section . word exec {}", "expected a section name"),
            ("section .data {}", "needs the 'exec'"),
            ("section .shstrtab exec {}", "reserved"),
            ("section .test exec align=0 {}", "power of two"),
            ("section .test exec align=12 {}", "power of two"),
            ("section .test exec align=128MiB {}", "output size"),
            ("section .test exec align=16 align=16 {}", "duplicate"),
            ("section .test exec exec {}", "duplicate"),
            ("section .test exec { cold f() {} }", "cannot override"),
            ("section .test exec { section .x exec {} }", "cannot be nested"),
            ("section .test exec { print(1) }", "expected a function"),
            ("section .test exec align=4 {}\nsection .test align=8 {}", "alignment conflicts"),
            ("section .test exec { f() {}", "unclosed section"),
        ]:
            with self.subTest(text=text):
                self.reject(text, message)
        for attr in ("write", "nobits", "noalloc", "addr=0"):
            self.reject(f"section .test exec {attr} {{}}", "unavailable for executable code")
        self.source("section .test exec { int answer() { return 42 } }")
        error = self.command("build", "--lib", "shared", "main.q", status=1)
        self.assertIn(b"require an executable", error.stderr)
        self.source("print(1)")
        for args in [("--layout", "--layout"), ("--diff", "--layout"), ("--asm", "--layout")]:
            self.assertIn(b"--layout", self.command("build", *args, status=1).stderr)

    def test_rejects_invalid_directory_bounds_permissions_and_names(self):
        self.source(PROGRAM)
        self.command("build")
        file = self.work / "main"
        raw = file.read_bytes()
        directory, = struct.unpack_from("<Q", raw, 40)
        text = sections(raw)[".text"][4]
        for offset, mask, reason in [
            (40, 1, b"section bounds"), (60, 1, b"section directory"), (62, 1, b"section directory"),
            (directory, 1, b"null section"), (directory + 72, 1, b"executable section"),
            (directory + 112, 3, b"section alignment"), (190, 1, b"section padding"),
            (raw.index(b".kernels"), 8, b"section name"), (len(raw) - 64 + 48, 2, b"name table"),
            (directory + 128 + 32, 128, b"section"), (24, 128, b"entry"),
        ]:
            changed = bytearray(raw)
            changed[offset] ^= mask
            if offset == 24:
                struct.pack_into("<Q", changed, 24, text - 1)
            file.write_bytes(changed)
            with self.subTest(offset=offset):
                report = self.command("verify", "main", "--file", "main.q", status=1).stderr
                self.assertIn(reason, report)
                self.assertNotIn(b"bytes match", report)
