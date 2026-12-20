import hashlib
import re
import subprocess

from support import CompilerCase, ROOT


class ListingTests(CompilerCase):
    def inspect(self, path="main", *flags):
        listing = self.command("build", "--asm", "-o", path, *flags).stdout
        image = (self.work / path).read_bytes()
        rows = {}
        decoded = bytearray()
        for line in listing.decode().splitlines():
            if line.endswith(":"):
                continue
            row = re.fullmatch(r"([0-9a-f]{8})  ([0-9a-f]{2,32}) +(.+)", line)
            self.assertIsNotNone(row, line)
            start = int(row[1], 16)
            raw = bytes.fromhex(row[2])
            self.assertEqual(start, len(decoded))
            decoded.extend(raw)
            if row[3].startswith("db "):
                self.assertEqual(bytes(int(s, 16) for s in row[3][3:].split(", ")), raw)
            else:
                rows[start] = (raw, row[3])
        self.assertEqual(bytes(decoded), image)
        self.assertTrue(rows)
        for _, instruction in rows.values():
            branch = re.match(r"(?:j\w+|call) (0x[0-9a-f]+)", instruction)
            if branch:
                self.assertIn(int(branch[1], 16), rows)
        return listing, rows

    def test_handwritten_header_and_syscalls(self):
        self.source('print("Hello, world!")')
        listing, rows = self.inspect()
        image = (self.work / "main").read_bytes()
        self.assertEqual(len(image), 375)
        self.assertEqual(hashlib.sha256(image).hexdigest(),
                         "97f4532febe93dac27b4395b2d0c2a124389b95d9bfcbfca57d4ee4d6fc2c8bd")
        self.assertEqual(hashlib.sha256(listing).hexdigest(),
                         "aff74ba9a7d7f64554405dcf11b5824878fa152346e44959d6ccdaf534c7da1f")
        self.assertEqual([s for _, s in rows.values()].count("syscall"), 3)
        for word in [b"cpuid", b"xgetbv", b"vzeroupper", b"xmm", b"ymm"]:
            self.assertNotIn(word, listing)
        self.assertIn(b"\n_start:\n", listing)
        self.assertIn(b"\nrt_output_zf:\n", listing)
        self.assertEqual(self.command("build", "--asm", "--target=v3", "--no-cache").stdout, listing)

    def test_each_feature_is_visible(self):
        for name, machine in [("popcount", "popcnt"), ("lzcnt", "lzcnt"), ("tzcnt", "tzcnt")]:
            with self.subTest(name=name):
                self.source(f"count(int x) {{ return {name}(x) }}\nprint(count(10))")
                fast = self.inspect()[0]
                self.assertIn(b"\ncount:\n", fast)
                self.assertIn(machine.encode() + b" ", fast)
                self.assertIn(b"cpuid", fast)
                self.assertNotIn(b"xgetbv", fast)
                slow = self.inspect("slow", "--target=v1")[0]
                self.assertNotIn(machine.encode() + b" ", slow)
                self.assertNotIn(b"cpuid", slow)

    def test_vector_operands_and_fallback(self):
        self.source("""a = float8(1, 2, 3, 4, -5, -6, -7, -8)
print(sqrt(a * a).sum(), fma(a, -2.0, a).sum())
""")
        fast = self.inspect()[0]
        for word in [b"vmulps ymm", b"vsqrtps ymm", b"vfmadd213ps ymm", b"vzeroupper", b"xgetbv"]:
            self.assertIn(word, fast)
        slow = self.inspect("slow", "--target=v1")[0]
        for word in [b"xgetbv", b"vfmadd", b"ymm", b"vzeroupper"]:
            self.assertNotIn(word, slow)
        self.assertIn(b"sqrtps xmm", slow)
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5),
                         subprocess.check_output([self.work / "slow"], timeout=5))

    def test_incremental_edit_removes_dead_cpu_requirement(self):
        template = "count(int x) { if x < 0 { return popcount(x) }\nreturn x }\nprint(count(ARG))"
        for arg in [-1, 1, -100, 0]:
            self.source(template.replace("ARG", str(arg)))
            self.command("build", "-j1")
            original = (self.work / "main").read_bytes()
            listing = self.inspect("main", "-j4")[0]
            self.assertEqual(b"cpuid" in listing, arg < 0)
            self.assertEqual(original, (self.work / "main").read_bytes())
            self.assertEqual(listing, self.command("build", "--asm", "--no-cache", "-j1").stdout)

    def test_archive_and_shared_exports(self):
        for kind, path in [("archive", "libapi.a"), ("shared", "libapi.so")]:
            for source, name in [((ROOT / "tests/abi/api.q").read_text(), b"twice"),
                                 ("int recent() target(v2, default) { return 3 }", b"recent")]:
                with self.subTest(kind=kind, name=name):
                    self.source(source)
                    flags = ["--lib", kind, "main.q"]
                    listing, _ = self.inspect(path, *flags)
                    self.assertIn(b"\nexport." + name + b":\n", listing)
                    self.assertIn(b"\n" + name + b":\n", listing)
                    image = (self.work / path).read_bytes()
                    self.command("build", "-o", path, *flags, "--no-cache")
                    self.assertEqual((self.work / path).read_bytes(), image)

    def test_instruction_boundaries_match_binutils(self):
        self.source((ROOT / "tests/perf/vector.q").read_text())
        listing, rows = self.inspect()
        self.assertEqual(listing, self.command("build", "--asm", "-j1").stdout)
        block = bytearray()
        offset = 0

        def check():
            raw = self.work / "code"
            raw.write_bytes(block)
            listing = subprocess.check_output(["objdump", "-D", "-b", "binary", "-m", "i386:x86-64",
                                               "-M", "intel", "-w", "-z", raw], text=True, timeout=5)
            lines = re.findall(r"^\s*([0-9a-f]+):\s*((?:[0-9a-f]{2} )+)", listing, re.M)
            self.assertNotIn("(bad)", listing)
            self.assertTrue(lines)
            for address, instruction in lines:
                self.assertEqual(bytes.fromhex(instruction), rows[offset + int(address, 16)][0])

        for at, (data, _) in rows.items():
            if at != offset + len(block):
                if block:
                    check()
                offset = at
                block.clear()
            block.extend(data)
        check()

    def test_ambiguous_commands_fail_before_output(self):
        self.source("print(3)")
        for flags in [("build", "--asm", "--asm"), ("build", "--diff", "--asm"), ("run", "--asm")]:
            self.assertIn(b"--asm", self.command(*flags, status=1).stderr)
            self.assertFalse((self.work / "main").exists())
