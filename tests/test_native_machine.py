import math
import os
import random
import shutil
import struct
import subprocess

from support import CompilerCase, ROOT


class MachineTests(CompilerCase):
    def test_runtime_context_queries_return_native_scalar_words(self):
        self.source("""
#import <thread>
noinline inspect() {
    n = thread.available()
    r = rand()
    start = clock.monotonic()
    sleep(0ns)
    end = clock.monotonic()
    print(n>0,cpu.here.page.size>0,r>=-2147483648 && r<=2147483647,end>=start)
}
inspect()
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"true true true true\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"rt_available", b"rt_random", b"rt_cpu_here"):
            self.assertIn(b"<" + helper + b"_native>", listing)
            self.assertNotIn(b"<" + helper + b">", listing)
        self.assertIn(b"<rt_time_native>", listing)
        self.assertNotIn(b"<rt_time_slot>", listing)

    def test_machine_profiles_and_tile_sizing(self):
        self.source("""
const TILE = comptime isqrt(target.cache.l2.size / (3 * sizeof(float)))
print(TILE, target.page.size, target.vector.bytes)
print(target.cache.l1d.size, target.cache.l1d.line, target.cache.l1d.ways)
print(target.cache.l2.size, target.cache.l2.line, target.cache.l2.ways)
print(target.cache.l3.size, target.cache.l3.line, target.cache.l3.ways)
print(target.tlb.l1d.entries, target.cores.p, target.cores.e)
""")
        profiles = [
            ("generic", 16384, 1, 131072, 1, 1),
            ("zen5", 49152, 12, 1048576, 16, 96),
            ("alderlake", 32768, 1, 1310720, 1, 1),
            ("icelake", 49152, 8, 524288, 8, 64),
        ]
        for name, l1, ways1, l2, ways2, tlb in profiles:
            for level in (1, 2, 3):
                with self.subTest(model=name, target=level):
                    width = 32 if level == 3 else 16
                    expected = (f"{math.isqrt(l2 // 12)} 4096 {width}\n{l1} 64 {ways1}\n"
                                f"{l2} 64 {ways2}\n0 64 1\n{tlb} 1 0\n")
                    out = self.command("run", "--cpu", name, f"--target=v{level}").stdout
                    self.assertEqual(out.decode(), expected)
        self.assertEqual(self.command("run").stdout,
                         self.command("run", "--target=x86-64-v3", "--cpu=generic").stdout)

    def test_comptime_branches_and_assertions(self):
        self.source("""
#import <math> as m
const LINE = comptime target.cache.l1d.line
const STOP = comptime floordiv(target.page.size, LINE)
comptime assert STOP >= 32 && target.os == linux
comptime assert sizeof(float) == 4 && sizeof(cpu.cache.l1d.size) == 8
comptime if target.arch == x86_64 && "windows" != target.os {
    print(target.arch, target.os, STOP, comptime m.isqrt(STOP))
} else { unavailable() }
comptime if target.vector.bytes == 32 { print("wide") }
else comptime if target.os == "linux" { print("fallback") }
""")
        for target, branch in [("v1", "fallback"), ("v2", "fallback"), ("v3", "wide")]:
            out = self.command("run", f"--target={target}").stdout
            self.assertEqual(out.decode(), f"x86_64 linux 64 8\n{branch}\n")
        self.command("build", "-o", "target")
        self.assertNotIn(b"/sys/devices", (self.work / "target").read_bytes())
        self.reject("comptime if false { missing() } else { active() }", "active")
        self.reject("comptime assert sizeof(float) > 4", "comptime assertion failed")
        self.reject("comptime if target.arch == x86_46 { print(1) }", "unknown target name")
        self.reject("comptime if 1 { print(1) }", "cannot convert")

    def test_determinism_and_failure_diagnostics(self):
        errors = [
            ("2147483647 + 1", "IntegerOverflow"),
            ("1 << 44", "InvalidShift"),
            ("floordiv(4, 0)", "DivisionByZero"),
            ("pow_mod(3, -1, 0)", "DivisionByZero"),
            ("isqrt(-0.01)", "failed with none"),
            ("ilog2(0)", "failed with none"),
            ("cpu.cache.l1d.size", "cannot read the running CPU"),
            ("cpu.here.vector.bytes", "cannot read the running CPU"),
            ("read_line(stdin)", "deterministic constant"),
            ("rand()", "deterministic constant"),
        ]
        for expression, diagnostic in errors:
            with self.subTest(expression=expression):
                self.reject(f"print(comptime {expression})", diagnostic)
        self.reject("x = 2\nprint(comptime x + 1)", "deterministic constant")
        self.reject("f(int n) { return comptime n + 1 }\nprint(f(1))", "deterministic constant")
        self.reject("isqrt(int n) { return n }\nprint(comptime isqrt(5))", "deterministic constant")
        expr = "1"
        for _ in range(12):
            expr = f"({expr} + {expr})"
        self.reject(f"print(comptime {expr})", "comptime evaluation budget exhausted")

    def test_machine_names_obey_lexical_scope(self):
        self.output("""
struct Pair { int x; int y }
target = Pair(2, 3)
cpu = Pair(5, 8)
print(target.x, cpu.y)
""", "2 8\n")
        self.reject("const x = 1\nx = 2", "immutable binding")
        self.reject("const x, y = 1, 2\ny = 3", "immutable binding")
        for field in ("cpu.here", "cpu.tlb.l2.entries", "target.here.page.size",
                      "target.cache.l1d.bytes", "cpu.cache.l4.size"):
            with self.subTest(field=field):
                self.reject(f"print({field})", "machine field")

    def test_machine_option_validation(self):
        self.source("print(target.vector.bytes)")
        for options, message in [
            (["--cpu=zen5", "--cpu=generic"], b"duplicate CPU model"),
            (["--cpu=generic", "--cpu=zen5"], b"duplicate CPU model"),
            (["--cpu=unknown"], b"unknown CPU model"),
            (["--cpu"], b"unknown CPU model"),
            (["--cpu="], b"unknown CPU model"),
        ]:
            with self.subTest(options=options):
                self.assertIn(message, self.command("build", *options, status=1).stderr)

    def test_integer_root_of_real_magnitude(self):
        rng = random.Random(397212)
        values = [-3.0, -0.5, -0.0, 0.0, 0.1, 0.999, 1.0, 1.99, 2.0, 9.0, 1e23]
        values += [float(2**64), math.nextafter(float(2**64), 0.0)]
        for _ in range(80):
            square = float(rng.randrange(2**32) ** 2)
            values.extend([math.nextafter(square, 0.0), square, math.nextafter(square, math.inf)])
        for ty in ("float", "double"):
            code = [f"check({ty} x) {{ print(isqrt(x) ?? (uint64) 77) }}"]
            expected = []
            for value in values:
                x = value if ty == "double" else struct.unpack("f", struct.pack("f", value))[0]
                code.extend([f"check({x})", f"print(isqrt(({ty}) {x}) ?? (uint64) 77)"])
                expected.extend([str(math.isqrt(int(x)) if 0 <= x < 2**64 else 77)] * 2)
            code.extend([f"check(({ty}) (0.0 / 0.0))", f"check(({ty}) (1.0 / 0.0))"])
            expected.extend(["77", "77"])
            with self.subTest(ty=ty):
                self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_runtime_cpu_snapshot_and_affinity(self):
        fields = [f"cache.{level}.{part}" for level in ("l1d", "l2", "l3")
                  for part in ("size", "line", "ways")]
        fields.extend(["tlb.l1d.entries", "page.size", "vector.bytes", "cores.p", "cores.e"])
        self.source("\n".join("print(" + ", ".join(f"{root}.{field}" for field in fields) + ")"
                              for root in ["cpu", "cpu.here"]))
        self.command("build")
        image = self.work / "main"
        self.assertIn(b"/sys/devices", image.read_bytes())
        allowed = os.sched_getaffinity(0)
        for count in sorted({1, len(allowed)}):
            with self.subTest(count=count):
                mask = set(sorted(allowed)[:count])
                out = subprocess.check_output([image], timeout=10, preexec_fn=lambda: os.sched_setaffinity(0, mask))
                startup, current = [[int(v) for v in line.split()] for line in out.splitlines()]
                if count == 1:
                    self.assertEqual(startup, current)
                for row in [startup, current]:
                    self.assertEqual(len(row), len(fields))
                    for pos in (0, 3, 6):
                        size, line, ways = row[pos:pos + 3]
                        self.assertGreater(line, 0)
                        self.assertGreater(ways, 0)
                        self.assertEqual(size % line, 0)
                    self.assertGreater(min(row[0], row[3], row[9]), 0)
                    self.assertEqual(row[10], os.sysconf("SC_PAGE_SIZE"))
                    self.assertIn(row[11], (16, 32, 64))
                    self.assertIn(row[12] + row[13], range(1, count + 1))

    def test_emulated_vector_width(self):
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("QEMU unavailable")
        self.source("print(cpu.vector.bytes, cpu.here.vector.bytes, target.vector.bytes)")
        self.command("build")
        self.assertNotIn(b"/sys/devices", (self.work / "main").read_bytes())
        for model, width in [("qemu64", 16), ("Nehalem", 16), ("max,-avx2", 16), ("max,-avx512f", 32)]:
            with self.subTest(model=model):
                out = subprocess.check_output([emulator, "-cpu", model, self.work / "main"], timeout=10)
                self.assertEqual(out, f"{width} {width} 32\n".encode())

    def test_only_reachable_cpu_reads_link_detection(self):
        for code in ["print(target.page.size)", "xs = [1, 2]\nprint(xs[0])",
                     "print(cpu.vector.bytes, cpu.here.cache.l1d.line)",
                     "unused() { return cpu.cores.e }\nprint(9)",
                     "comptime if false { print(cpu.here.cache.l3.size) }\nprint(9)"]:
            with self.subTest(code=code):
                self.source(code)
                self.command("build")
                self.assertNotIn(b"/sys/devices", (self.work / "main").read_bytes())
        self.source("int answer() { return 7 }")
        self.command("build", "--lib", "shared", "main.q", "-o", "answer.so")
        library = (self.work / "answer.so").read_bytes()
        self.assertNotIn(b"/sys/devices", library)
        self.assertNotIn(b".bss", library)

    def test_incremental_model_changes_and_runtime_relocations(self):
        code = """tile() { return comptime isqrt(target.cache.l2.size / (3 * sizeof(float))) }
dynamic() { return cpu.here.page.size + cpu.page.size }
main() { print(tile(), dynamic(), 1) }
"""
        self.source(code)
        self.command("build", "--cpu=zen5")
        self.source(code.replace("(), 1)", "(), 2)"))
        for name, tile in [("zen5", 295), ("generic", 104), ("icelake", 209), ("alderlake", 330)]:
            with self.subTest(profile=name):
                log = self.command("build", "--timings", f"--cpu={name}").stderr
                if name == "zen5":
                    self.assertIn(b"checked 2   encoded 2", log)
                image = self.work / "main"
                self.assertEqual(subprocess.check_output([image], timeout=5), f"{tile} 8192 2\n".encode())
                self.command("build", "--no-cache", f"--cpu={name}", "-o", "cold")
                self.assertEqual(image.read_bytes(), (self.work / "cold").read_bytes())

    def test_cpu_hints(self):
        self.source("print(64, 4096, 32768, 1048576, cpu.page.size)")
        output = self.command("hints", "cpu", "--cpu=zen5").stdout
        for message in (b"zen5 profile", b"target.cache.l1d.line", b"target.cache.l1d.size",
                        b"target.page.size", b"target.cache.l2.size", b"load startup CPU data"):
            self.assertIn(message, output)
        self.assertFalse((self.work / "main").exists())

    def test_snapshot_first_use_and_concurrent_c_exports(self):
        self.source("""
int _cores() target(v3, default) { return 1 if cpu.cores.p > 1 || cpu.cores.e > 1 else 0 }
int cores() { return _cores() }
int recent() target(v2, default) { return 1 if cpu.here.page.size == 4096 else 0 }
int simple() { return 77 }
int indirect(int a, int b, int c, int d, int e, int f) {
    return f if _cores() == 1 else e
}
""")
        for mode, suffix in [("archive", "a"), ("shared", "so")]:
            with self.subTest(mode=mode):
                file = f"libmachine.{suffix}"
                args = ["build", "--lib", mode, "main.q", "-o", file]
                self.command(*args)
                first = (self.work / file).read_bytes()
                self.assertIn(b".bss", first)
                self.command(*args)
                self.assertEqual(first, (self.work / file).read_bytes())
                if mode == "shared":
                    table = subprocess.check_output(["readelf", "-lW", file], cwd=self.work, timeout=5)
                    segments = [line.split() for line in table.splitlines() if line.lstrip().startswith(b"LOAD")]
                    self.assertEqual([fields[6:-1] for fields in segments], [[b"R", b"E"], [b"RW"]])
                else:
                    table = subprocess.check_output(["readelf", "-Wr", file], cwd=self.work, timeout=5)
                    self.assertEqual(table.count(b"R_X86_64_PC32"), 3)
                subprocess.run(["cc", "-std=c17", "-pthread", "-O2", "-Wall", "-Wextra", "-Werror",
                                "-I.", ROOT / "tests/abi/machine.c", f"./{file}", "-o", "host"],
                               cwd=self.work, timeout=15, check=True)
                subprocess.run(["./host"], cwd=self.work, timeout=15, check=True)
