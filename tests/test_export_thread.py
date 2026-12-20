import subprocess

from support import CompilerCase, ROOT


class LibraryThread(CompilerCase):
    exports = """single_thread int identity(int x) { return x }
single_thread int panic(DivisionByZero | IntegerOverflow) ratio(int a, int b) { return floordiv(a, b) }
int? nonzero(int x) single_thread { if x == 0 { return none } return x }
int panic(IntegerOverflow) sum6(int a, int b, int c, int d, int e, int f) single_thread { return a+b+c+d+e+f }
"""

    def library(self, mode, filename):
        args = ["--lib", mode, "-o", filename, "main.q"]
        listing = self.command("build", *args, "--asm").stdout
        product = self.work / filename
        header = self.work / "libowner.h"
        expected = (product.read_bytes(), header.read_bytes())
        for flags in ([], ["-j1", "--no-cache"], ["-j4"]):
            self.command("build", *args, *flags)
            self.assertEqual((product.read_bytes(), header.read_bytes()), expected)
        return listing

    def test_single_owner_first_call_race(self):
        machine = "single_thread int topology() target(v2, default) { return 1 if cpu.cores.p > 1 else 0 }\n"
        mixed = "int unrestricted(int i) { return i }\n"
        for mode, filename in (("shared", "libowner.so"), ("archive", "libowner.a")):
            for extra, defines in (("", []), (machine, ["-DTEST_MACHINE"]),
                                   (mixed, ["-DTEST_MIXED"])):
                with self.subTest(mode=mode, extra=extra):
                    self.source(self.exports + extra)
                    listing = self.library(mode, filename)
                    self.assertIn(b"fs:[0]", listing)
                    self.assertIn(b"lock cmpxchg", listing)
                    self.assertNotIn(b"rt_thread_start", listing)
                    self.assertNotIn(b"rt_thread_join", listing)
                    self.assertEqual(b"cpuid" in listing, extra == machine)
                    self.assertEqual(b"xgetbv" in listing, extra == machine)
                    hints = self.command("hints", "mem", "--lib", mode, "main.q").stdout
                    self.assertEqual(b"lwmalloc single-threaded" in hints, extra != mixed)
                    self.assertEqual(b"multithreaded C exports" in hints, extra == mixed)
                    subprocess.run(["cc", "-std=c17", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror",
                                    "-I.", *defines, ROOT / "tests/abi/owner.c", f"./{filename}", "-o", "host"],
                                   cwd=self.work, timeout=15, check=True)
                    subprocess.run(["./host"], cwd=self.work, timeout=10, check=True)

    def test_change_thread_setting_invalidates_cached_abi(self):
        for marked in (False, True, False):
            prefix = "single_thread " if marked else ""
            self.source(prefix + "int identity(int x) { return x }")
            listing = self.library("shared", "libowner.so")
            self.assertEqual(b"rt_export_owner" in listing, marked)
            self.assertEqual(b"fs:[0]" in listing, marked)
            self.assertEqual(b".bss" in (self.work / "libowner.so").read_bytes(), marked)
            self.assertEqual(b"PANIC_WRONG_THREAD" in (self.work / "libowner.h").read_bytes(), marked)
            for instruction in (b"cpuid", b"xgetbv", b"rt_thread_start", b"rt_thread_join"):
                self.assertNotIn(instruction, listing)

    def test_reject_conflicts_and_header_collisions(self):
        for text, message in [
            ("single_thread int a() single_thread { return 1 }", b"duplicate single_thread"),
            ("single_thread int a() { return 1 }\nint a_result() { return 2 }", b"collision"),
            ("apply (alloc = lwmalloc(threaded = false))\nint a() { return 1 }", b"multithreaded C exports")
        ]:
            with self.subTest(message=message):
                self.source(text)
                result = self.command("build", "--lib", "shared", "main.q", "-o", "libowner.so", status=1)
                self.assertIn(message, result.stderr)
                self.assertFalse((self.work / "libowner.so").exists())
                self.assertFalse((self.work / "libowner.h").exists())
