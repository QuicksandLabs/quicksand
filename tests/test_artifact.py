import hashlib
import hmac
import os
import struct
import subprocess

from support import CompilerCase, QS, ROOT


class ArtifactTests(CompilerCase):
    def asset(self, text, name="image", *options):
        self.source(text)
        self.command("build", "--no-cache", "-o", name, *options)
        return self.work / name

    def verify(self, name="image", *options):
        return self.command("verify", name, "--file", self.path, *options, status=1).stderr

    def test_formats_and_mutations(self):
        library = (ROOT / "tests/abi/api.q").read_text()
        startup = "int recent() target(v2, default) { return 1 if cpu.here.page.size == 4096 else 0 }"
        fixtures = [
            ('print("hello")', "hello", []),
            ("int main() { return 0 }", "empty", []),
            ("atomic int n\nprint(n.add(1))", "atomic", []),
            ("atomic int n\nprint([n.add(1)])", "atomic-list", []),
            ("twice(int n) { return n*2 }\nprint(twice(11))", "scalar", []),
            ((ROOT / "tests/examples/primes.q").read_text(), "native", []),
        ]
        for mode, ext in [("archive", ".a"), ("shared", ".so")]:
            for src, name in [(library, "libapi"), (startup, "libcpu")]:
                fixtures.append((src, name + ext, ["--lib", mode, "main.q"]))
        for text, name, options in fixtures:
            with self.subTest(name=name):
                file = self.asset(text, name, *options)
                original = file.read_bytes()
                file.chmod(0o400)
                report = self.verify(name)
                self.assertIn(b"unverified", report)
                self.assertIn(b"bytes match", report)
                self.assertIn(hashlib.sha256(original).hexdigest().encode(), report)
                self.assertEqual(original, file.read_bytes())
                if "QS_IMAGE_TEST" in os.environ:
                    subprocess.run([os.environ["QS_IMAGE_TEST"], file], timeout=20, check=True)
        self.assertFalse((self.work / "cache").exists())

    def test_changed_input_and_profile(self):
        self.asset('print("original")', "image", "--target=v1")
        self.assertIn(b"processor profile", self.verify())
        self.assertIn(b"bytes match", self.verify("image", "--target=v1"))
        self.source('print("altered!")')
        self.assertIn(b"file offset", self.verify("image", "--target=v1"))

    def test_clean_build_detects_instruction_and_data_changes(self):
        file = self.asset('print("one")')
        original = file.read_bytes()
        entry = struct.unpack_from("<Q", original, 24)[0]
        for offset in [entry, entry + 6, original.index(b"one\n"), len(original) - 1]:
            with self.subTest(offset=offset):
                changed = bytearray(original)
                changed[offset] ^= 2
                file.write_bytes(changed)
                self.assertIn(f"differs from clean build at file offset {offset:#x}".encode(), self.verify())
        file.write_bytes(original + b"trailing")
        self.assertIn(b"invalid segment", self.verify())

    def test_layout_diagnostics(self):
        file = self.asset('print("hello")')
        original = file.read_bytes()
        for offset, reason in [
            (0, b"ELF header"), (4, b"ELF header"), (18, b"ELF header"), (24, b"entry point"),
            (56, b"header count"), (64, b"segment"), (68, b"permissions"),
            (120, b"segment"), (124, b"permissions"), (168, b"segment")
        ]:
            with self.subTest(offset=offset):
                changed = bytearray(original)
                changed[offset] ^= 4 if offset == 56 else 1
                file.write_bytes(changed)
                error = self.verify()
                self.assertIn(b"file offset", error)
                self.assertIn(reason, error)
        for n in [0, 1, 16, 63, 64, 150, len(original) - 1]:
            file.write_bytes(original[:n])
            self.assertIn(b"file offset", self.verify())

    def test_library_names_and_indirection(self):
        source = "int descriptor() target(v2, default) { return 1 if cpu.here.page.size == 4096 else 0 }"
        for mode, name in [("archive", "libabc.a"), ("shared", "libabc.so")]:
            file = self.asset(source, name, "--lib", mode, "main.q")
            original = file.read_bytes()
            for field in ([b"descriptor", b".bss", b".shstrtab", b".text"] +
                          ([b"quicksand.o", b".rela.text"] if mode == "archive" else [b".dynsym", b".hash"])):
                with self.subTest(mode=mode, field=field):
                    changed = bytearray(original)
                    changed[original.index(field)] = 0
                    file.write_bytes(changed)
                    self.assertIn(b"file offset", self.verify(name))

    def test_untrusted_file_types_and_sizes(self):
        target = self.asset('print("ok")')
        link = self.work / "alias"
        link.symlink_to(target)
        os.mkfifo(self.work / "pipe")
        large = self.work / "large"
        with large.open("wb") as stream:
            stream.truncate((128 << 20) + 1)
        for path in [link, large, self.work / "pipe", self.work, self.work / "missing"]:
            with self.subTest(path=path):
                self.assertNotIn(b"bytes match", self.verify(path))

    def test_matching_image_is_not_proof(self):
        file = self.asset('print("unchanged")')
        evidence = self.work / "bundle"
        evidence.write_bytes(hashlib.sha256(file.read_bytes()).digest())
        response = self.verify(file, "--evidence", evidence)
        self.assertIn(b"cannot replay", response)
        self.assertIn(b"proof kernel", response)
        self.assertIn(b"no independent host binary proof", self.command("verify", "--compiler", QS, status=1).stderr)
        old = file.read_bytes()
        self.source('print("replacement")')
        self.command("build", "--verified", "-o", file, status=1)
        self.assertEqual(old, file.read_bytes())

    def test_layout_checked_on_cache_hit(self):
        self.source('print("cache")')
        self.command("build")
        image = self.work / "main"
        original = image.read_bytes()
        cache = self.work / "cache" / "quicksand"
        entry, = [p for p in cache.glob("qs-*.bin") if original in p.read_bytes()]
        key = (self.work / "state" / "quicksand" / "cache-key").read_bytes()
        for offset in [24, 68, 124, original.index(b"64-v3") + 4]:
            with self.subTest(offset=offset):
                data = bytearray(entry.read_bytes())
                data[data.index(original) + offset] ^= 1
                data[:32] = hmac.digest(key, bytes.fromhex(entry.stem[3:]) + data[32:], hashlib.sha256)
                entry.write_bytes(data)
                self.assertIn(b"cache miss", self.command("build", "--timings").stderr)
                self.assertEqual(original, image.read_bytes())
                self.assertIn(b"cache hit", self.command("build", "--timings").stderr)
