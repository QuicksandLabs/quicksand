import os
import subprocess

from support import CompilerCase


class Numa(CompilerCase):
    def build(self, *flags):
        assembly = self.command("build", "--asm", *flags).stdout
        return (self.work / "main").read_bytes(), assembly

    def test_target_without_allocations_preserves_exact_image(self):
        for text in ('print("Hello, world!")', "print(5)", """
if false { apply (alloc = alloc.on(0)) { print([1, 2]) } }
print(1)
"""):
            with self.subTest(text=text):
                self.source(text)
                binary, asm = self.build()
                self.assertEqual((binary, asm), self.build("--numa"))
                self.assertNotIn(b"\nrt_numa_enter:", asm)
                self.assertNotIn(b"\nplace_mapping:", asm)
                self.assertNotIn(b"cpuid", asm)
                self.assertNotIn(b"xgetbv", asm)
                self.assertIn(b"without reachable allocations", self.command("hints", "mem", "--numa").stdout)

    def test_target_in_cache_and_native_images(self):
        for threaded, call in ((False, "print(values(9))"), (True, "print(join(thread.start(values, 9)))")):
            for level in (1, 3, 4):
                with self.subTest(threaded=threaded, level=level):
                    target = f"--target=v{level}"
                    self.source("values(int x) { return [x, x + 1] }\n" + call)
                    original, scalar = self.build(target)
                    self.assertNotIn(b"\nnode_cache:", scalar)
                    self.assertNotIn(b"\nplace_mapping:", scalar)
                    placed, listing = self.build(target, "--numa")
                    self.assertNotEqual(original, placed)
                    self.assertIn(b"\nplace_mapping:", listing)
                    self.assertIn(b"\nnode_cache:", listing)
                    self.assertNotIn(b"\nrt_numa_enter:", listing)
                    for check in (b"cpuid", b"xgetbv"):
                        self.assertNotIn(check, listing)
                    self.assertEqual(b"lock " in listing, threaded)
                    self.assertIn(b"local node", self.command("hints", "mem", target, "--numa").stdout)
                    self.assertEqual(self.command("run", target, "--numa").stdout, b"[9, 10]\n")
                    self.assertEqual((placed, listing), self.build(target, "--numa", "-j1", "--no-cache"))
                    self.assertEqual((original, scalar), self.build(target, "-j4"))
                    self.assertEqual((placed, listing), self.build(target, "--numa", "-j4"))
                    if qemu := os.getenv("QS_QEMU"):
                        result = subprocess.run([qemu, "-cpu", "qemu64", "./main"], cwd=self.work,
                                                capture_output=True, timeout=10)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertEqual(result.stdout, b"[9, 10]\n")

    def test_first_allowed_node_and_interleaving(self):
        with open("/proc/self/status", encoding="utf-8") as status:
            mask = next(line.split()[1] for line in status if line.startswith("Mems_allowed_list:"))
        node = int(mask.split(",")[0].split("-")[0])
        for method in (f"alloc.on({node})", "alloc.interleaved()"):
            with self.subTest(method=method):
                self.source(f"""
worker(int n) {{ return [n, n + 1] }}
placed() {{
    apply (alloc = {method}) {{
        a = join(thread.start(worker, 8))
        thread.scope {{
            apply (alloc = {method}) {{ thread.start(worker, 4) }}
        }}
        return a
    }}
}}
match placed() {{
    ok(x) => {{ print(x) }}
    err(_) => {{ print("blocked") }}
}}
""")
                binary, assembly = self.build()
                self.assertIn(b"\nrt_numa_enter:", assembly)
                self.assertIn(b"\nplace_mapping:", assembly)
                self.assertNotIn(b"cpuid", assembly)
                self.assertEqual((binary, assembly), self.build("--numa", "--no-cache"))
                self.assertIn(b"explicit allocator policy", self.command("hints", "mem").stdout)
                result = self.command("run")
                if result.stdout == b"blocked\n":
                    self.source(f"apply (alloc = {method}) {{ print([1,2]) }}")
                    self.assertIn(b"Denied", self.command("run", status=1).stderr)
                else:
                    self.assertEqual(result.stdout, b"[8, 9]\n")

    def test_dynamic_out_of_range_does_not_leak_context(self):
        self.output("""
place(int id) { apply (alloc = alloc.on(id)) { return [id, id] } }
for i in [-1, 1024, 2147483647] {
    match place(i) { err(_) => { print("denied") } }
    print([i])
}
""", "denied\n[-1]\ndenied\n[1024]\ndenied\n[2147483647]\n")

    def test_invalid_placement(self):
        for policy, message in [
            ("alloc.on(-1)", "memory node must be between"),
            ("alloc.on(1024)", "memory node must be between"),
            ("alloc.on(0.5)", "cannot convert double"),
            ("alloc.on()", "expected alloc.on"),
            ("alloc.on(0, 1)", "expected alloc.on"),
            ("alloc.interleaved(2)", "expected alloc.on"),
            ("alloc.on(node = 0)", "expected alloc.on"),
        ]:
            with self.subTest(policy=policy):
                self.reject(f"apply (alloc = {policy}) {{ print([1]) }}", message)

    def test_options(self):
        self.source('print("tiny")')
        failure = self.command("build", "--numa", "--numa", status=1)
        self.assertIn(b"duplicate NUMA target", failure.stderr)
