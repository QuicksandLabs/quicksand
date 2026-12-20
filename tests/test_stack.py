import json
import os
import re
import shutil
import subprocess

from support import CompilerCase


class Stack(CompilerCase):
    def test_recursion_limit_at_the_mapping_boundary(self):
        for n in (1, 2, 10, 11, 12, 23, 24, 60, 96, 192):
            with self.subTest(limit=n):
                self.output(f"""
int panic descend(int n) recursion({n}) {{
    if n == 0 {{ return thread.available() }}
    return descend(n - 1)
}}
match descend({n}) {{ panic(e) => print(e) }}
""", "RecursionLimitExceeded\n")

    def test_too_deep_in_a_worker(self):
        self.output("""
int err(TooDeep) down() recursion(48) { return down() }
worker() { match down() { err(e) => print(e) } }
t = thread.start(worker)
join(t)
worker()
""", "TooDeep\nTooDeep\n")

    def test_mutual_recursion_restores_depth(self):
        self.output("""
int panic a(int n) recursion(4) {
    if n == 0 { return 17 }
    return b(n - 1)
}
int panic b(int n) recursion(6) { return a(n) }
print(a(3))
match a(4) { panic(e) => print(e) }
print(a(3))
""", "17\nRecursionLimitExceeded\n17\n")
        report = self.command("stack").stdout
        self.assertIn(b"unknown call a at line 6", report)
        self.assertIn(b"unknown call b at line 4", report)

    def test_proven_peak_and_separate_worker_boundary(self):
        self.source("""int panic unbounded(int x) { return unbounded(x + 1) }
int panic descend(int n) recursion(192) {
    if n == 0 { return thread.available() }
    return descend(n - 1)
}
outer() { return descend(191) }
if false { print(unbounded(1)) }
print(cpu.cores.p)
print(outer() >= 1)
t = thread.start(descend, 191)
print(join(t) >= 1)
""")
        report = self.command("stack").stdout
        self.assertRegex(report, rb"main: frame \d+ bytes, peak \d+ bytes, limiting call outer at line 9")
        self.assertIn(b"limiting call descend at line 6", report)
        result = self.command("run").stdout.splitlines()
        self.assertGreaterEqual(int(result[0]), 0)
        self.assertEqual(result[1:], [b"true", b"true"])

    def test_input_does_not_overlap_dispatch_and_coverage_slots(self):
        data = b"a" * 9215 + b"\r\n" + b"b" * 9600 + b"\n"
        for target in ("", "target(v3, default)"):
            with self.subTest(target=target):
                self.source(f"""
probe() {target} {{ return read_line(stdin) }}
test "read" {{
    print(probe().len(), probe().len())
}}
""")
                run = self.command("test", stdin=data)
                self.assertEqual(run.stdout, b"9215 9600\nPASS read\n")
                cover = self.command("cover", "--format=json", stdin=data)
                self.assertEqual(cover.stderr, run.stdout)
                rows = json.loads(cover.stdout)["coverage"]
                hits = sum(r["hits"] for r in rows if r["kind"] == "instance" and r["name"] == "probe")
                self.assertEqual(hits, 2)

    def test_only_reachable_storage_is_mapped(self):
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("qemu-x86_64 is unavailable")
        for source, pages in [
            ('print("hello")', 0),
            ("print(thread.available())", 6),
            ("while false { print(read_line(stdin)) }\nprint(thread.available())", 6),
            ('print(read_line(stdin) ?? "")', 7),
            ("int panic f() { return f() }\nmatch f() { panic(e) => print(e) }", 133),
        ]:
            with self.subTest(source=source):
                self.source(source)
                self.command("build", "--target=v3")
                run = subprocess.run([emulator, "-cpu", "qemu64", "-strace", self.work / "main"],
                                     capture_output=True, input=b"", timeout=10)
                self.assertEqual(run.returncode, 0, run.stderr)
                mappings = re.findall(rb"\bmmap\([^,]+,\s*(\d+),\s*PROT_NONE", run.stderr)
                self.assertEqual([int(n) for n in mappings], [pages * 4096] if pages else [])
