import json
import os
from pathlib import Path
import re
import struct
import subprocess
import unittest

from example_runner import emulator
from support import CompilerCase


TARGETS = {"aarch64": "armv8.2-a", "riscv64": "rv64gc"}


class CrossCase(CompilerCase):
    def output(self, text, expected):
        self.source(text)
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target, "--asm")
                self.expect(target, expected.encode())

    def build(self, target, *options):
        output = self.command("build", "--target=" + target, *options).stdout
        return (self.work / "main").read_bytes(), output

    def run_target(self, target, **kwargs):
        qemu = emulator(target)
        if not qemu:
            self.skipTest("requires qemu-" + target)
        options = dict(cwd=self.work, input=b"", capture_output=True, timeout=10)
        options.update(kwargs)
        result = subprocess.run([qemu, self.work / "main"], **options)
        self.assertGreaterEqual(result.returncode, 0, result.stderr)
        return result

    def expect(self, target, output, status=0, diagnostics=b""):
        result = self.run_target(target)
        self.assertEqual(result.returncode, status, result.stderr)
        self.assertEqual(result.stderr, diagnostics)
        self.assertEqual(result.stdout, output)


class CrossOutput(CrossCase):
    def test_target_selection_and_artifact_cache(self):
        self.source("""comptime if target.arch == aarch64 { print("arm") }
else comptime if target.arch == riscv64 { print("risc") }
else { print("x86") }
print(target.arch, target.os, target.vector.bytes)
""")
        images = {}
        for arch, profile in TARGETS.items():
            with self.subTest(arch=arch):
                image, raw = self.build(arch, "--build-record")
                images[arch] = image
                facts = {(r["subject"], r["field"]): r["value"] for r in json.loads(raw)}
                self.assertEqual(facts["program", "target"], f"Linux {arch} {profile}")
                self.assertEqual(facts["image", "CPU guard"], "none")
                self.assertEqual(image, self.build(profile, "-j1")[0])
                self.assertEqual(image, self.build(profile, "-j4", "--no-cache")[0])
                self.command("build", env=dict(os.environ, QSARCH=arch, QSOS="linux"))
                self.assertEqual(image, (self.work / "main").read_bytes())
                target = "--target=" + profile
                self.assertIn(profile.encode(), self.command("lower", target).stdout)
                self.assertIn(arch.encode(), self.command("hints", "size", target).stdout)
                self.assertIn(profile.encode(), self.command("lower", "--forms", target).stdout)
                self.assertIn(arch.encode(), self.command("prove", "--assumptions", target).stdout)
        self.assertNotEqual(*images.values())
        self.assertEqual(self.command("run").stdout, b"x86\nx86_64 linux 32\n")
        for arch, image in images.items():
            with self.subTest(execution=arch):
                self.assertEqual(image, self.build(arch)[0])
                self.expect(arch, b"arm\naarch64 linux 16\n" if arch == "aarch64" else b"risc\nriscv64 linux 0\n")

    def test_elf_permissions_and_exact_instruction_listing(self):
        self.source('print("hello")')
        for arch in TARGETS:
            with self.subTest(arch=arch):
                arm = arch == "aarch64"
                image, listing = self.build(arch, "--asm")
                self.assertEqual(image, self.build(arch)[0])
                self.assertEqual(image[:7], b"\x7fELF\x02\x01\x01")
                self.assertEqual(struct.unpack_from("<HHI", image, 16), (3, 183 if arm else 243, 1))
                self.assertEqual(struct.unpack_from("<QQQI", image, 24), (176, 64, 0, 0 if arm else 4))
                self.assertEqual(struct.unpack_from("<HHH", image, 52), (64, 56, 2))
                load = struct.unpack_from("<IIQQQQQQ", image, 64)
                self.assertEqual(load, (1, 5, 0, 0, 0, len(image), len(image), 65536 if arm else 4096))
                self.assertEqual(struct.unpack_from("<IIQQQQQQ", image, 120), (0x6474e551, 6, 0, 0, 0, 0, 0, 16))
                self.assertIn(b"_start:", listing)
                self.assertIn(b"rt_output:", listing)
                self.assertIn(b"svc #0" if arm else b"ecall", listing)
                self.assertIn(b"adrp " if arm else b"auipc ", listing)
                self.assertIn(b"bl " if arm else b"jal ra,", listing)
                self.assertNotIn(b"syscall", listing)
                rebuilt = bytearray()
                for address, field in re.findall(rb"(?m)^([a-f0-9]{8})  ([a-f0-9]+)  ", listing):
                    self.assertEqual(int(address, 16), len(rebuilt))
                    rebuilt.extend(bytes.fromhex(field.decode()))
                self.assertEqual(bytes(rebuilt), image)
                layout = self.build(arch, "--layout")[1]
                self.assertIn(b"output and error", layout)
                self.assertIn(b".text", layout)
                self.assertIn(b".rodata", layout)

    def test_global_atomic_loads_and_stores(self):
        self.output("""
atomic int count = -7
atomic int8 small = -3
atomic uint16 wide = 65000
atomic bool ready
noinline int panic(IntegerOverflow) read_all() { return count.load(acquire) + small.load() + wide.load(relaxed) }
print(read_all(), ready.load())
count.store(40, release)
small.store(-100)
wide.store(7, relaxed)
ready.store(true)
print(read_all(), ready.load(), small.load(relaxed))
""", "64990 false\n-53 true -100\n")
        for target in TARGETS:
            with self.subTest(target=target):
                listing = self.build(target, "--asm")[1]
                self.assertIn(b"ldar" if target == "aarch64" else b"fence", listing)

    def test_global_atomic_updates_at_each_width(self):
        self.output("""
atomic int count = 5
atomic int8 small = 1
atomic bool flag
atomic uint16 wide = 300
atomic int8 low = -5
atomic wrap uint8 wraps = 250
print(count.add(3), count.fetch_add(2), count.sub(1), count.fetch_sub(4), count.load())
print(count.cas(5, 9), count.cas(5, 10), count.swap(15), count.load())
print(small.add(2), flag.swap(true), wide.fetch_sub(1), low.sub(3), wraps.add(10))
print(small.cas(3, 9), low.cas(0, 1), wide.swap(7), small.load(), low.load(), wide.load(), flag.load())
match small.add(120) { panic(reason) => print(reason) }
print(small.load())
""", "8 8 9 9 5\ntrue false 9 15\n3 false 300 -8 4\ntrue false 299 9 -8 7 true\nIntegerOverflow\n9\n")

    def test_function_values_in_records(self):
        self.output('twice(int x) { return x * 2 }\ndataclass Rule { str name; fn(int) -> int panic act }\nchoose(bool doubling) {\n    if doubling { return Rule("double", twice) }\n    return Rule("next", (x) { return x + 100 })\n}\nr = choose(false)\ns = choose(true)\nprint(r.name, r.act(1), s.name, s.act(1))\n', "next 101 double 2\n")
        self.source("""dataclass Rule { str name; fn(int) -> int panic act }
noinline use(Rule r) { return r.act(1) }
let n = 7
print(use(Rule("add", (x) { return x + n })))
""")
        for target in TARGETS:
            with self.subTest(target=target):
                result = self.command("build", "--target=" + target, status=1)
                self.assertIn(b"captures variables", result.stderr)

    def test_function_values_chosen_per_record(self):
        self.output('dataclass Rule { str name; fn(int) -> int panic act; fn(int) -> bool panic keep }\na(int x) { return x + 1 }\nb(int x) { return x * 3 }\nc(int x) { return x - 4 }\neven(int x) { return x % 2 == 0 }\nbig(int x) { return x > 10 }\napply_rule(Rule r, int v) {\n    w = r.act(v)\n    if r.keep(w) { return w }\n    return 0\n}\nprint(apply_rule(Rule("a", a, even), 5), apply_rule(Rule("b", b, big), 5), apply_rule(Rule("c", c, even), 9), apply_rule(Rule("d", (x) { return x * x }, big), 4))\n', "6 15 0 16\n")

    def test_integer_parsing(self):
        self.output('noinline parse(str text) {\n    match int.parse(text) {\n        ok(n) => return n\n        err(_) => return -1\n    }\n}\nnoinline small(str text) {\n    match int8.parse(text) {\n        ok(n) => return (int) n\n        err(_) => return 99\n    }\n}\nnoinline unsigned_value(str text) {\n    match uint64.parse(text) {\n        ok(n) => return n\n        err(_) => return (uint64) 7\n    }\n}\nprint(parse("42"), parse("-17"), parse("+5"), parse(""), parse("-"), parse("12a"), parse("9223372036854775807"), parse("-9223372036854775808"), parse("9223372036854775808"))\nprint(small("127"), small("-128"), small("128"), small("-129"), small("+"))\nprint(unsigned_value("18446744073709551615"), unsigned_value("18446744073709551616"), unsigned_value("-1"))\nprint(int.parse("37") + 5, "balance".len())\n', "42 -17 5 -1 -1 -1 -1 -1 -1\n127 -128 99 99 99\n18446744073709551615 7 7\n42 7\n")
        self.output('noinline big(str text) {\n    match int64.parse(text) {\n        ok(n) => return n\n        err(_) => return (int64) -1\n    }\n}\nnoinline word(str text) {\n    match uint8.parse(text) {\n        ok(n) => return (int) n\n        err(_) => return -1\n    }\n}\nprint(big("9223372036854775807"), big("-9223372036854775808"), big("9223372036854775808"), big("-9223372036854775809"), big("00012"), big("-0"))\nprint(word("255"), word("256"), word("+0"), word("-0"), word(" 1"))\n', "9223372036854775807 -9223372036854775808 -1 -1 12 0\n255 -1 0 -1 -1\n")

    def test_quantity_parsing(self):
        self.output('noinline parse(str text) {\n    match int(ms).parse(text) {\n        ok(n) => return (int) n\n        err(_) => return -1\n    }\n}\nprint(parse("25ms"), parse("25s"), parse("ms"), parse("-3ms"), parse("4mss"), parse(""), parse("7xms"))\n', "25 -1 -1 -3 -1 -1 -1\n")

    def test_capturing_lambdas_passed_by_value(self):
        self.output('noinline apply_twice(fn(int) -> int panic f, int v) { return f(f(v)) }\nrun(int n) {\n    add = (x) { return x + n }\n    return apply_twice(add, 1)\n}\nprint(run(5), run(10))\n', "11 21\n")
        self.output("""make(int offset) { return (int x) { return x + offset } }
noinline use(int v) {
    let f = make(v)
    return f(1) + f(2)
}
print(use(3), use(10))
""", "9 23\n")

    def test_text_before_a_pause_in_one_expression(self):
        self.output('class H {\n    saved = none\n    handle {\n        W(), k => { saved = k }\n        G(), k => {\n            saved(5)\n            k()\n        }\n    }\n}\nget() { return perform W() }\njob() { print("value", get()) }\napply (h = H()) {\n    t = start(job)\n    t()\n    perform G()\n}\n', "value 5\n")
        self.output('class Ask {\n    saved = none\n    handle {\n        Get(int n), k => { saved = k }\n        Give(int v), k => {\n            saved(v)\n            k()\n        }\n    }\n}\nint panic sum_to(int n) recursion(5) {\n    if n == 0 { return 0 }\n    x = perform Get(n)\n    rest = sum_to(n - 1)\n    return x + rest\n}\njob() { print("total", sum_to(3)) }\napply (a = Ask()) {\n    t = start(job)\n    t()\n    perform Give(10)\n    perform Give(20)\n    perform Give(30)\n}\n', "total 60\n")

    def test_plain_records_pass_and_return_by_value(self):
        self.output("""
struct Point {
    int x
    float y
}
struct Big {
    int a
    int b
    float c
    int8 d
    Point p
    Point q
    bool e
    int f
    float g
    int h
}
noinline make(int n) { return Big(n, n * 2, 0.25, 3, Point(n + 1, 1.5), Point(n + 2, 2.5), true, 9, 0.75, 11) }
noinline total(Big big, int extra, float scale) {
    return big.a + big.b + big.d + big.p.x + big.q.x + big.f + big.h + extra + (int) (big.c + big.p.y + big.q.y + big.g + scale)
}
noinline bump(Big big) {
    mut out = big
    out.q.y += 1.0
    out.h += 100
    return out
}
noinline pair(Point a, Point b, Point c, Point d, Point e, int tail) { return a.x + b.x + c.x + d.x + e.x + tail + (int) (a.y + e.y) }
leaf(Point p) { return Point(p.x * 3, p.y * 2.0) }
let b = make(5)
print(total(b, 7, 0.75))
let c = bump(b)
print(c.q.y, c.h, c.e, c.d)
print(pair(Point(1, 0.5), Point(2, 0.5), Point(3, 0.5), Point(4, 0.5), Point(5, 1.5), 6))
let l = leaf(Point(4, 1.25))
print(l.x, l.y)
""", "63\n3.5 111 true 3\n23\n12 2.5\n")

    def test_records_with_text_fields_pass_by_value(self):
        self.output("""
struct Tag {
    str name
    int n
    float w
}
noinline label(Tag t, str suffix) { return Tag(t.name, t.n + 1, t.w * 2.0) }
noinline show(Tag t) { print(t.name, t.n, t.w) }
let t = label(Tag("box", 3, 0.5), "x")
show(t)
""", "box 4 1.0\n")

    def test_local_atomics_and_atomic_pointers(self):
        self.output("""
atomic int g = 40
bump(atomic int *cell, int by) {
    let before = cell->fetch_add(by)
    return before, cell->load()
}
swap_in(atomic int *cell, int next) { return cell->swap(next), cell->cas(next, next + 1), cell->load() }
flags(atomic bool *flag) {
    let was = flag->load()
    flag->store(true)
    return was, flag->load()
}
demo() {
    atomic int count = 5
    atomic int8 small = 1
    atomic bool flag
    atomic uint16 wide = 300
    atomic int32 mid = -7
    print(count.add(3), count.fetch_add(2), count.sub(1), count.fetch_sub(4), count.load())
    print(count.cas(5, 9), count.cas(5, 10), count.swap(15), count.load())
    print(small.add(2), flag.swap(true), wide.fetch_sub(1), mid.sub(3), small.cas(3, 9), small.load(), wide.load(), mid.load())
    print(bump(&count, 4), bump(&g, 2))
    print(swap_in(&count, 1), swap_in(&g, 7))
    atomic bool other
    print(flags(&other), other.load())
    match small.add(120) { panic(reason) => print(reason) }
    print(small.load())
}
demo()
""", "8 8 9 9 5\ntrue false 9 15\n3 false 300 -10 true 9 299 -10\n(15, 19) (40, 42)\n(19, true, 2) (42, true, 8)\n(false, true) true\nIntegerOverflow\n9\n")

    def test_fixed_array_search(self):
        self.output("""
noinline probe(int8 values[5], int8 needle) {
    return values.count(needle), values.index(needle) ?? -1
}
noinline wide(uint16 values[3], uint16 needle) { return values.index(needle) ?? 99, values.count(needle) }
noinline flags(bool values[4]) { return values.count(true), values.index(false) ?? -1 }
sample(int8 n) {
    int8 values[5] = [n, -3, 7, -3, n]
    uint16 big[3] = [65535, 7, 65535]
    bool marks[4] = [true, true, false, true]
    return probe(values, -3), probe(values, n), probe(values, 100), wide(big, 65535), wide(big, 3), flags(marks)
}
print(sample(5))
print(sample(-3))
""", "((2, 1), (2, 0), (0, -1), (0, 2), (99, 0), (3, 2))\n((4, 0), (4, 0), (0, -1), (0, 2), (99, 0), (3, 2))\n")

    def test_heap_limits_on_functions_that_do_not_allocate(self):
        self.output("""
noinline scale(int n) heap(0) {
    mut total = 0
    for i in 0..n { total += i * 3 }
    return total
}
noinline pick(int code) heap(64, static) {
    if (code > 2) { return code * 2 }
    return -code
}
print(scale(4), pick(1), pick(5))
""", "30 -1 10\n")

    def test_records_holding_pointers_pass_by_value(self):
        self.output("""
dataclass Acc { int total }
dataclass Holder { Acc* p; int k }
noinline make(Acc* a, int k) { return Holder(a, k) }
noinline bump(Holder h) {
    h.p->total += h.k
    return h.p->total
}
mut acc = Acc(1)
let h = make(&acc, 3)
print(bump(h), bump(h))
acc.total = 100
print(bump(h), acc.total)
""", "4 7\n103 103\n")

    def test_stack_and_recursion_limits(self):
        self.output("""
int err(TooDeep) panic down(int n) recursion(3) {
    if (n == 0) { return 0 }
    return down(n - 1) + 1
}
int panic dive(int n) {
    if (n == 0) { return 0 }
    return dive(n - 1) + 1
}
int panic capped(int n) stack(4096) {
    return dive(n)
}
noinline report(int n) {
    match down(n) { ok(v) => print("down", n, v) err(e) => print("down", n, e) panic(e) => print("p", e) }
}
noinline probe(int n) {
    match capped(n) { ok(v) => print("capped", n, v) panic(e) => print("capped", n, e) }
}
for n in 0..4 { report(n) }
probe(3)
probe(100000)
probe(5)
report(2)
""", "down 0 0\ndown 1 1\ndown 2 2\ndown 3 TooDeep\ndown 4 TooDeep\ncapped 3 3\ncapped 100000 StackOverflow\ncapped 5 5\ndown 2 2\n")

    def test_large_stack_limit_is_not_a_signed_displacement(self):
        self.output("""
noinline int panic generous(int n) stack(4294967295) { return n + 1 }
noinline int panic exact(int n) stack(512KiB) { return generous(n) + 1 }
for i in 1..3 {
    match exact(i) { ok(v) => print(v) panic(e) => print(e) }
}
""", "3\n4\n5\n")

    def test_fixed_array_equality(self):
        self.output("""
noinline same(int8 a[3], int8 b[3]) {
    if (a == b) { return 1 }
    if (a != b) { return 2 }
    return 3
}
sample(int8 n) {
    int8 a[3] = [n, -2, 3]
    int8 b[3] = [5, -2, 3]
    bool c[2] = [true, false]
    bool d[2] = [true, n == 5]
    return same(a, b), a == b, c == d, c != d
}
print(sample(5), sample(4))
""", "(1, true, false, true) (2, false, true, false)\n")

    def test_handler_state_lives_in_global_cells(self):
        self.output("""
class Clock {
    int now
    handle {
        Now(), k => k(now)
        Sleep(ms), k => {
            now += ms
            k()
        }
    }
}
int panic(IntegerOverflow) wait_twice(int step) {
    perform Sleep(step)
    perform Sleep(step)
    return perform Now()
}
apply (clock = Clock(5)) { print(wait_twice(10)) }
""", "25\n")

    def test_constant_status_omits_output_setup(self):
        self.source("int main() { return 232 }")
        for arch in TARGETS:
            with self.subTest(arch=arch):
                image, listing = self.build(arch, "--asm")
                self.assertLess(len(image), 240)
                self.assertNotIn(b"rt_output:", listing)
                self.assertEqual(listing.count(b"svc #0" if arch == "aarch64" else b"ecall"), 1)
                self.assertIn(b"peak 0 bytes", self.command("stack", "--target=" + arch).stdout)
                self.expect(arch, b"", 232)

    def test_wide_constants_embedded_nul_and_page_crossings(self):
        text = "πabc" * 16385
        self.source('print("a\\0b", utf16("😀"), -7.25, 42, true)\nprint("' + text + '")\nprint("done")')
        expected = ("a\0b 😀 -7.25 42 true\n" + text + "\ndone\n").encode()
        for arch in TARGETS:
            with self.subTest(arch=arch):
                self.build(arch)
                self.expect(arch, expected)

    def test_output_failure_reports_source_line(self):
        self.source('\n\nprint("first")\nprint("unreachable")')
        for arch in TARGETS:
            with self.subTest(arch=arch), open("/dev/full", "wb") as full:
                self.build(arch)
                result = self.run_target(arch, capture_output=False, stdout=full, stderr=subprocess.PIPE)
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stderr, b"err at line 3: WriteFailed\n")

    def test_sibling_tail_calls_reuse_one_frame(self):
        self.output("""
noinline int panic one(int n) {
    if n == 0 { return 0 }
    become two(n - 1, n, n + 3)
}
noinline int panic two(int n, int a, int b) {
    if n == 0 { return a + b }
    become three(n - 1, b, a + 1, a, b - 1, a, b, a, b, 5, 6, 7)
}
noinline int panic three(int n, int a, int b, int c, int d, int e, int f, int g, int h, int i, int j, int k) {
    if n == 0 { return a + b + c + d + e + f + g + h + i + j + k }
    become one(n - 1)
}
print(one(30000), one(30001), one(30002))
print(three(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11))
print(three(7, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11))
""", "0 5 46\n66\n0\n")
        for target in TARGETS:
            with self.subTest(target=target):
                report = self.command("stack", "--target=" + target).stdout.decode()
                peaks = re.findall(r"(?:one|two|three): frame \d+ bytes, peak (\d+) bytes, limiting tail jump", report)
                self.assertEqual(len(peaks), 3, report)
                self.assertEqual(len(set(peaks)), 1)
                self.assertLess(int(peaks[0]), 512)
                image, listing = self.build(target, "--asm", "--no-cache", "-j1")
                self.assertEqual(self.build(target, "-j4")[0], image)
                code = listing.split(b"\ntwo:\n", 1)[1].split(b"\n\n", 1)[0]
                self.assertRegex(code, rb"\b(b|j|jal zero,|jr) ?.*three")

    def test_sibling_tail_calls_move_floats_text_and_stack_arguments(self):
        self.output("""
noinline double panic mix(int n, double a, float b, str s, double c, double d, double e, double f, double g, double h, double i, float j, int k, str t) {
    if n <= 0 { return a + b * 2.0 + c * 3.0 + d * 4.0 + e * 5.0 + f * 6.0 + g * 7.0 + h * 8.0 + i * 9.0 + j * 10.0 + k * 1000 + s.len() * 0.25 + t.len() * 0.0625 }
    become xim(t, k, j, i, h, g, f, e, d, c, s, b, a, n - 1)
}
noinline double panic xim(str t, int k, float j, double i, double h, double g, double f, double e, double d, double c, str s, float b, double a, int n) {
    become mix(n, a + 1.0, b, t, c, d, e, f, g, h, i, j, k + 1, s)
}
print(mix(0, 1.0, 2.0, "left", 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11, "right"))
print(mix(3, 1.0, 2.0, "left", 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11, "right"))
print(mix(20001, 1.0, 2.5, "left", 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.5, 11, "right"))
""", "11386.3125\n14389.5\n20032393.5\n")
        self.output("""
struct Point { int x; double y; str name }
struct Pair { int a; int b }
noinline Point panic walk(int n, Point p, Pair q) {
    if n == 0 { return Point(p.x + q.a, p.y, p.name) }
    become back(q, n - 1, Point(p.x + 1, p.y + 0.5, p.name), "x")
}
noinline Point panic back(Pair q, int n, Point p, str tag) {
    if n == 0 { return Point(q.b, p.y, tag) }
    become walk(n - 1, p, Pair(q.b, q.a))
}
noinline show(Point p) { print(p.x, p.y, p.name) }
show(walk(0, Point(5, 1.5, "home"), Pair(100, 200)))
show(walk(1, Point(5, 1.5, "home"), Pair(100, 200)))
show(walk(2, Point(5, 1.5, "home"), Pair(100, 200)))
show(walk(10000, Point(5, 1.5, "home"), Pair(100, 200)))
""", "105 1.5 home\n200 2.0 x\n206 2.0 home\n5105 2501.5 home\n")

    def test_tail_chains_and_returning_calls_share_a_stack_bound(self):
        self.output("""
noinline int panic outer(int n) {
    if n <= 0 { return 1 }
    let inner = helper(n)
    become next(n - 1, inner)
}
noinline int panic next(int n, int seen) {
    if seen > 1000000 { return seen }
    become outer(n)
}
noinline int panic helper(int n) { return n * 2 + leaf(n) }
noinline int panic leaf(int n) { return n % 7 }
noinline int panic deep(int n) {
    if n == 0 { return 0 }
    return deep(n - 1) + 1
}
noinline int panic into(int n) { become deep(n) }
noinline int panic around(int n) {
    if n <= 0 { return 3 }
    return hop(n) + 1
}
noinline int panic hop(int n) { become around(n - 1) }
print(outer(500000), outer(500001))
print(into(100), around(100))
""", "1000004 1000007\n100 103\n")
        for target in TARGETS:
            with self.subTest(target=target):
                report = self.command("stack", "--target=" + target).stdout.decode()
                bounded = re.findall(r"(?:outer|next): frame \d+ bytes, peak (\d+) bytes, limiting tail jump", report)
                self.assertEqual(len(bounded), 2, report)
                self.assertEqual(len(set(bounded)), 1)
                for name in ("into", "around", "hop"):
                    self.assertRegex(report, rf"{name}: frame \d+ bytes, peak unknown")

    def test_joined_text_frees_and_reuses_blocks(self):
        self.output("""noinline grow(int n) {
    s = ""
    i = 0
    while i < n {
        s = s + "abcdefghij"
        i = i + 1
    }
    return s
}
noinline same(str word) { return word }
noinline pick(bool loud, str word) {
    t = "quiet"
    if loud { t = word + "!" }
    return t
}
base = grow(10000)
total = 0
i = 0
while i < 20000 {
    t = same(base + "!")
    total = total + t.len()
    i = i + 1
}
twice = base
twice += twice
print(total, twice.len(), pick(true, "go"), pick(false, "go"))
""", "2000020000 200000 go! quiet\n")

    def test_scalar_lists_grow_copy_and_cross_calls(self):
        self.output("""noinline evens(int n) {
    list(int) out = []
    i = 0
    while i < n {
        out.append(i * 2)
        i = i + 1
    }
    return out
}
noinline total(list(int) xs) {
    t = 0
    for x in xs { t = t + x }
    return t
}
noinline same(list(int) xs) { return xs }
big = evens(5000)
saved = copy(big)
big[0] = -1
list(int8) small = [1, -2]
small.append(-128)
list(bool) flags = [true]
flags.append(false)
churn = 0
k = 0
while k < 2000 {
    churn = churn + same(evens(50)).len()
    k = k + 1
}
print(total(big), saved[0], big[0], 4998 in big, big.count(6), small, flags, churn, same(saved).len())
""", "24994999 0 -1 true 1 [1, -2, -128] [true, false] 100000 5000\n")

    def test_slices_of_joined_text_borrowed_text_and_lists(self):
        self.output("""noinline join(str a, str b) { return a + b }
noinline middle(str s) {
    m = s[1:4]
    return copy(m.strip())
}
noinline total(list(int) xs) {
    t = 0
    for x in xs { t = t + x }
    return t
}
noinline count(int n) {
    t = 0
    i = 0
    while i < n {
        s = join("ab", "cd")
        v = s[1:3]
        t = t + v.len()
        i = i + 1
    }
    return t
}
text = join("abc", "bcd")
first = text[1:4]
second = first[1:]
print(first, second, middle(" xy "), count(1000))
text += "!"
list(int) xs = [1, 2, 3, 4, 5]
xs.append(6)
w = xs[2:5]
print(text, total(xs[1:3]), w, total(w))
""", "bcb cb xy 2000\nabcbcd! 5 [3, 4, 5] 12\n")

    def test_double_lists(self):
        self.output("""noinline total(list(double) xs) {
    t = 0.0
    for x in xs { t = t + x }
    return t
}
list(double) a = [1.5, 2.25]
a.append(-0.125)
a[0] = 10.0
print(a, total(a), a[1], a.len(), a[1:])
""", "[10.0, 2.25, -0.125] 12.125 2.25 3 [2.25, -0.125]\n")

    def test_record_lists(self):
        self.output("""struct P { int x; bool on }
struct Q { P a; uint16 b }
noinline total(list(P) ps) {
    t = 0
    for p in ps { if p.on { t = t + p.x } }
    return t
}
noinline make(int n) {
    list(P) out = []
    for i in 0..n { out.append(P(i * 3, i % 2 == 0)) }
    return out
}
ps = make(10)
ps[3] = P(100, true)
list(Q) qs = []
for i in 0..40 { qs.append(Q(P(i, true), (uint16)(i * i))) }
qs[2].b = 77
s = 0
for q in qs { s = s + q.a.x + q.b }
c = copy(ps)
c[0] = P(9, true)
print(total(ps), ps.len(), s, qs[2].a.x, qs[39].b, total(c), P(6, true) in ps, ps[:2])
""", "190 11 23033 2 1521 199 true [P(x=0, on=true), P(x=3, on=false)]\n")

    def test_list_changes(self):
        self.output("""noinline tidy(list(int) xs) {
    ys = xs[1:]
    ys.insert(0, 50)
    ys.insert(-1, 7)
    ys.insert(ys.len(), -3)
    gone = ys.remove(1)
    last = ys.pop()
    ys.reverse()
    ys.extend(ys)
    ys.sort()
    print(gone, last, ys)
    return ys.len()
}
list(int8) small = [-5, 3, -128, 127, 0]
small.sort()
list(uint16) wide = [700, 3, 65535]
for i in 0..300 { wide.insert(i % 3, (uint16)(i * 7)) }
wide.sort()
print(tidy([4, 9, 1, 8]), small, wide[0], wide[150], wide.pop(), wide.len())
""", "9 -3 [1, 1, 7, 7, 8, 8, 50, 50]\n8 [-128, -5, 0, 3, 127] 0 1036 65535 303\n")

    def test_wide_text(self):
        self.output("""noinline widen(str s) { return utf16(s) }
noinline grow(utf16 w, int n) {
    mut growable(utf16) acc = copy(w)
    mut i = 0
    while i < n {
        acc += utf16("é𐐨")
        i = i + 1
    }
    return acc
}
w = widen("東京" + "x")
g = grow(w, 300)
part = copy(g[2:7])
print(w, w.len(), str(w).len(), g.len(), str(g).len(), part, str(part), w + part, w == widen("東京x"))
""", "東京x 3 7 903 1807 xé𐐨é xé𐐨é 東京xxé𐐨é true\n")

    def test_slices_kept_after_their_owner_changes(self):
        self.output("""noinline window(int n) {
    values = [i * 2 for i in 1..n]
    sample = values[1:4]
    head = sample[:2]
    values[1] = 99
    values.append(7)
    print(values, sample, head, head.sum())
}
noinline checked(list(int8) xs) { return xs.sum() }
window(5)
match checked([100, 100]) {
    ok(v) => print(v)
    panic(IntegerOverflow _) => print("overflow")
}
""", "[2, 99, 6, 8, 10, 7] [4, 6, 8] [4, 6] 10\noverflow\n")

    def test_formatted_reals(self):
        self.output("""noinline show(double x, float y) { return "[" + str(x) + "|" + str(y) + "]" + f" {x * 2.0}!" }
print(show(1.5, 0.1), show(-0.0, 3.0), show(1e300, 1e-10), show(123456789.125, -2.5))
print(3.25)
""", "[1.5|0.1] 3.0! [-0.0|3.0] -0.0! [1e+300|1e-10] 2e+300! [123456789.125|-2.5] 246913578.25!\n3.25\n")

    def test_number_tables(self):
        self.output("""noinline fill(int n) {
    dict(int, int) d = {}
    for i in 0..n { d[i % 37] = i }
    return d
}
d = fill(500)
s = set(int)()
for k, v in d.items() { if v % 2 == 0 { s.add(k) } }
c = copy(d)
print(d.len(), d[5], d.pop(5), d.get(5) ?? -1, 5 in c, c == d, s.len(), d.len())
dict(int8, bool) flags = {1: true, -2: false}
flags[-2] = true
print(flags, s == s)
""", "37 486 486 -1 true false 19 36\n{1: true, -2: true} true\n")

    def test_table_loops_inside_generators(self):
        self.output("""noinline f(dict(int, int) d) {
    let g = (k * 10 + v for k, v in d.items() if v > 1)
    print(g.next() ?? -1)
    for x in g { print(x) }
}
f({1: 1, 2: 2, 3: 3})
""", "22\n33\n")

    def test_tables_without_printed_numbers(self):
        self.output("""noinline f(int n) {
    dict(int, int) d = {}
    d[n] = 1
    if n in d { print("yes") }
}
f(3)
""", "yes\n")

    def test_text_lists(self):
        self.output("""noinline words(int n) {
    mut list(str) out = []
    for i in 0..n { out.append("w" + str(i * 7)) }
    return out
}
noinline total(list(str) xs) {
    mut t = 0
    for x in xs { t += x.len() }
    return t
}
noinline shout(list(str) xs, str sep) {
    return xs.join(sep)
}
mut ws = words(6)
print(ws, total(ws), shout(ws, "+"))
ws.insert(2, "mid" + str(ws.len()))
ws.insert(0, "first")
let p = ws.pop()
let r = ws.remove(1)
print(ws, p, r)
ws.reverse()
ws[1] = "set" + str(total(ws))
ws.extend(words(2))
let c = copy(ws)
ws[0] = "changed"
print(ws, c, ws.len(), c.len())
let s = ws[2:5]
print(s, s.len(), shout(s, ""))
mut dict(str, int) d = {}
for w in c { d[w + "!"] = w.len() }
let ks = d.keys()
print(ks, d.values(), ks.len())
mut set(str) seen = set(str)()
for w in ks { seen.add(copy(w[0:2])) }
print(seen)
""", '[w0, w7, w14, w21, w28, w35, w42] 19 w0+w7+w14+w21+w28+w35+w42\n[first, w7, mid7, w14, w21, w28, w35] w42 w0\n[changed, set23, w21, w14, mid7, w7, first, w0, w7, w14] [w35, set23, w21, w14, mid7, w7, first, w0, w7, w14] 10 10\n[w21, w14, mid7] 3 w21w14mid7\n[w35!, set23!, w21!, w14!, mid7!, w7!, first!, w0!] [3, 5, 3, 3, 4, 2, 5, 2] 8\n{w3, se, w2, w1, mi, w7, fi, w0}\n')

    def test_text_split_and_search(self):
        self.source("""noinline count(xs) { return xs.len() }
noinline parts(str s, str sep) {
    let xs = s.split(sep)
    mut total = 0
    for x in xs { total += x.len() }
    print(xs, count(xs), total, xs.join("|"))
    mut kept = copy(xs)
    kept.append("end")
    kept[0] = "start"
    print(kept, s.split(sep, 1), s.split(sep, 0))
}
parts("a::b::::cc::" + "x", "::")
parts("none", ",")
parts("" + "", ",")
parts("aaa" + "a", "aa")
noinline g(int n) {
    mut xs = ["pear", "apple", "fig" + str(n), "apple", ""]
    print("apple" in xs, "kiwi" in xs, xs.count("apple"), xs.index("fig3"))
    let ys = copy(xs)
    print(xs == ys, xs != ys)
    xs.sort()
    print(xs, xs == ys)
}
g(3)
parts("x", "")
""")
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target)
                result = self.run_target(target)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, b'[a, b, , cc, x] 5 5 a|b||cc|x\n[start, b, , cc, x, end] [a, b::::cc::x] [a::b::::cc::x]\n[none] 1 4 none\n[start, end] [none] [none]\n[] 1 0 \n[start, end] [] []\n[, , ] 3 0 ||\n[start, , , end] [, aa] [aaaa]\ntrue false 2 2\ntrue false\n[, apple, apple, fig3, pear] false\n')

    def test_text_reversal_and_ascii_case(self):
        self.output("""noinline loud(str s) { return s.upper() }
noinline quiet(ascii s) { return s.lower() }
let t = "Hello, World [az@AZ`{]" + "!"
print(loud(t), quiet(ascii(t)), t.lower().upper().reversed(), "".upper().len())
noinline bytes(str text) { return text.reversed() }
noinline wide(utf16 text) { return text.reversed() }
noinline eight(utf8 text) { return text.reversed() }
print(bytes("abcd" + "e"), wide("é😀中"), eight(utf8("xé😀" + "中")))
""", 'HELLO, WORLD [AZ@AZ`{]! hello, world [az@az`{]! !]{`ZA@ZA[ DLROW ,OLLEH 0\nedcba 中😀é 中😀éx\n')

    def test_unicode_case(self):
        self.output("""noinline up(utf8 s) { return s.upper() }
noinline down(utf8 s) { return s.lower() }
noinline wup(utf16 s) { return s.upper() }
noinline wdown(utf16 s) { return s.lower() }
let t = utf8("ßtraße ΣΑΣ ὈΔΥΣΣΕΎΣ ΐ ﬃ " + "𐐨𐐀 x'Σ. Σ")
print(up(t), down(t), down(up(t)))
let w = utf16(t)
print(wup(w), wdown(w), wdown(w[1:]))
""", "SSTRASSE ΣΑΣ ὈΔΥΣΣΕΎΣ Ϊ́ FFI 𐐀𐐀 X'Σ. Σ ßtraße σας ὀδυσσεύς ΐ ﬃ 𐐨𐐨 x'ς. σ sstrasse σας ὀδυσσεύς ΐ ffi 𐐨𐐨 x'ς. σ\nSSTRASSE ΣΑΣ ὈΔΥΣΣΕΎΣ Ϊ́ FFI 𐐀𐐀 X'Σ. Σ ßtraße σας ὀδυσσεύς ΐ ﬃ 𐐨𐐨 x'ς. σ traße σας ὀδυσσεύς ΐ ﬃ 𐐨𐐨 x'ς. σ\n")

    def test_text_repetition_and_heap_limits(self):
        self.source("""noinline triple(str text) { return text*3 }
noinline unit_copy(str text) heap(0) { return text*1 }
noinline empty_copy(str text) heap(0) { return text*0 }
noinline wide_repeat(utf16 text) { return text*2 }
noinline grow(str text, int n) {
    mut result = text + "!"
    result *= n
    return result
}
noinline repeated_result(str text, int n) {
    let source=text+"!"
    let repeated=source*n
    return repeated*n
}
noinline denied(str text) heap(0) { return text * 2 }
let utf16 text = "é𐐨"
print(triple("ab"),unit_copy("ab"),empty_copy("ab"),sep="|")
print(grow("ab", 3), grow("ab", 1), grow("ab", 0), grow("ab", -1), grow("", 5))
print(wide_repeat(text), wide_repeat(text[1:]).len())
print(repeated_result("x",2),repeated_result("x",1),repeated_result("x",0),sep="|")
match denied("q") {
    ok(v) => print(v)
    err(OutOfMemory _) => print("no memory")
}
let big = "xy" * 3
print(big, big * 1000000000)
""")
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target)
                result = self.run_target(target)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, b'ababab|ab|\nab!ab!ab! ab!   !!!!!\n\xc3\xa9\xf0\x90\x90\xa8\xc3\xa9\xf0\x90\x90\xa8 4\nx!x!x!x!|x!|\nno memory\n')

    def test_records_returning_built_text(self):
        self.output("""dataclass Player { str name; int number }
noinline make(int n) { return Player("p" + str(n), n) }
noinline pick(str a, str b, int n) { return (a + "!", n, b) }
noinline both(str s) {
    let t = s + s
    return (t, copy(t[1:3]))
}
mut total = 0
for i in 0..5 {
    let p = make(i)
    total += p.name.len()
    let q = pick("x" + str(i), "lit", i)
    print(p, q, both("ab" + str(i)))
}
print(total, pick("a", "b", 1))
noinline split2(str s) { return (s[0:1], s[1:]) }
noinline turn(str s) {
    let parts = split2(s)
    return (parts.1 + parts.0, copy(parts.0))
}
let w = turn("hello" + "!")
print(w, split2("ab" + "c"))
""", 'Player(name=p0, number=0) (x0!, 0, lit) (ab0ab0, b0)\nPlayer(name=p1, number=1) (x1!, 1, lit) (ab1ab1, b1)\nPlayer(name=p2, number=2) (x2!, 2, lit) (ab2ab2, b2)\nPlayer(name=p3, number=3) (x3!, 3, lit) (ab3ab3, b3)\nPlayer(name=p4, number=4) (x4!, 4, lit) (ab4ab4, b4)\nPlayer(name=p5, number=5) (x5!, 5, lit) (ab5ab5, b5)\n12 (a!, 1, b)\n(ello!h, h) (a, bc)\n')

    def test_record_lists_with_text(self):
        self.output("""dataclass Player { str name; int number }
noinline roster(int n) {
    mut list(Player) team = []
    for i in 0..n { team.append(Player("p" + str(i), i * 2)) }
    team.append(Player("lit", 9))
    return team
}
noinline show(list(Player) team) {
    mut total = 0
    for p in team { total += p.name.len() + p.number }
    print(team, total, team[1].name, team.len())
}
mut t = roster(3)
show(t)
t[0].name = "zed" + str(t.len())
t[1] = Player("one", 1)
let c = copy(t)
t[2].number = 77
show(t)
show(c)
print(Player("lit", 9) in t, t[1:3])
""", '[Player(name=p0, number=0), Player(name=p1, number=2), Player(name=p2, number=4), Player(name=p3, number=6), Player(name=lit, number=9)] 32 p1 5\n[Player(name=zed5, number=0), Player(name=one, number=1), Player(name=p2, number=77), Player(name=p3, number=6), Player(name=lit, number=9)] 107 one 5\n[Player(name=zed5, number=0), Player(name=one, number=1), Player(name=p2, number=4), Player(name=p3, number=6), Player(name=lit, number=9)] 34 one 5\ntrue [Player(name=one, number=1), Player(name=p2, number=77)]\n')

    def test_text_tables(self):
        self.output("""noinline index(str letters) {
    dict(str, int) where = {}
    for i in 0..letters.len() - 1 { where[letters[i:i + 1] + "!"] = i }
    return where
}
noinline names(int n) {
    dict(int, str) d = {}
    for i in 0..n { d[i % 5] = "n" + str(i) }
    return d
}
w = index("abac")
d = names(12)
c = copy(d)
gone = d.pop(3)
print(w, w["a!"], "b!" in w, w.get("zz") ?? -1, d, gone, c == d, c[3], c.len())
set(str) s = set(str)()
for k, v in c.items() { s.add(v + str(k)) }
print(s, "n103" in s)
""", "{a!: 2, b!: 1, c!: 3} 2 true -1 {0: n10, 1: n11, 2: n12, 4: n9} n8 false n8 5\n{n100, n111, n122, n83, n94} false\n")

    def test_formatted_text(self):
        self.output("""noinline show(int n, str s) { return f"n={n} s={s}!" }
noinline mix(int8 a, uint16 b, bool c, int big) { return f"{a}|{b}|{c}|{big}|" }
total = 0
i = 0
while i < 500 {
    total = total + show(i, "x").len()
    i = i + 1
}
print(show(42, "hi"), mix(-128, 65535, true, -2147483647 - 1), mix(0, 7, false, 2000000000), "v" + str(-15), total)
""", "n=42 s=hi! -128|65535|true|-2147483648| 0|7|false|2000000000| v-15 4890\n")

    def test_unproved_text_views_are_copied(self):
        self.output("noinline id(str p) { return p }\nnoinline f(str a, str b) {\n    v = id(b) + a\n    return (id(b) + v[:2]) + (\"a\" + v)\n}\nprint(f(\"hi\", \"yo\"))\n",
                    "yoyoayohi\n")

    def test_joined_text_refuses_unproved_lifetimes(self):
        cases = {
            "list(float) xs = [1.5]\nxs.append(2.0)\nprint(xs.len())":
                b"this list",
            "list(double) xs = [1.5]\nxs.append(0.5)\nxs.sort()\nprint(xs)":
                b"this list change",
            "noinline f(list(int) xs) { xs.reverse() }\nf([1, 2])":
                b"changing a borrowed list",
            "noinline f(dict(int, int) d) { d[1] = 2 }\nf({3: 4})":
                b"changing a borrowed table",
            "dict(int, double) d = {1: 0.5}\nprint(d == d)":
                b"comparing these tables",
        }
        for text, message in cases.items():
            self.source(text)
            for arch, profile in TARGETS.items():
                with self.subTest(arch=arch, text=text):
                    result = self.command("build", "--target=" + profile, status=1)
                    self.assertIn(message + b" is unavailable on " + arch.encode(), result.stderr)

    def test_unsupported_architecture_and_directives_are_errors(self):
        for args, env in [
            (["--target=aarch64"], {"QSARCH": "amd64"}),
            (["--target=v3"], {"QSARCH": "riscv64"}),
            (["--target=rv32gc"], {}),
            (["--target=aarch64", "--cpu=zen5"], {}),
            (["--target=riscv64", "--numa"], {}),
            ([], {"QSOS": "windows"}),
            ([], {"QSCHIP": "unknown"}),
        ]:
            with self.subTest(args=args, env=env):
                self.source("print(1)")
                self.command("build", *args, env=dict(os.environ, **env), status=1)
                self.assertFalse((self.work / "main").exists())
        self.source("ebx int n = 12\nprint(n)")
        for arch in TARGETS:
            with self.subTest(arch=arch):
                error = self.command("build", "--target=" + arch, status=1).stderr
                self.assertIn(arch.encode(), error)
                self.assertFalse((self.work / "main").exists())

    def test_replay_rejects_corrupt_instructions_and_wrong_isa(self):
        self.source('print("ok")')
        for arch in TARGETS:
            with self.subTest(arch=arch):
                image = self.build(arch)[0]
                target = "--target=" + arch

                def verify(arg=target):
                    return self.command("verify", "main", "--file", "main.q", arg, status=1).stderr

                self.assertIn(b"bytes match", verify())
                self.assertIn(b"invalid ELF header", verify("--target=v1"))
                for offset, word, reason in [
                    (176, 0xffffffff, b"unknown or truncated instruction"),
                    (176, 0x17ffffff if arch == "aarch64" else 0xffdff06f, b"branch outside"),
                    (180, 0x90000fe1 if arch == "aarch64" else 0x10000597, b"invalid constant reference"),
                    (68, 7, b"invalid segment"),
                ]:
                    broken = bytearray(image)
                    struct.pack_into("<I", broken, offset, word)
                    (self.work / "main").write_bytes(broken)
                    self.assertIn(reason, verify())

    @unittest.skipUnless(os.environ.get("QS_IMAGE_TEST"), "requires the artifact validator")
    def test_structural_decoder_fuzz(self):
        validator = Path(os.environ["QS_IMAGE_TEST"]).resolve()
        self.source('print("hello", true)')
        for arch in TARGETS:
            with self.subTest(arch=arch):
                self.build(arch)
                subprocess.run([validator, self.work / "main"], check=True, timeout=30)
