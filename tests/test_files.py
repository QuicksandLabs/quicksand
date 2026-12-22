import fcntl
import os
import resource
import select
import signal
import subprocess
from pathlib import Path

from support import CompilerCase, QS


def child_processes(parent):
    try:
        return Path(f"/proc/{parent}/task/{parent}/children").read_text().split()
    except FileNotFoundError:
        children = []
        for entry in Path("/proc").iterdir():
            if not entry.name.isdecimal():
                continue
            try:
                status = (entry / "status").read_text()
            except (FileNotFoundError, ProcessLookupError, PermissionError):
                continue
            for line in status.splitlines():
                if line.startswith("PPid:"):
                    if line.split()[1] == str(parent):
                        children.append(entry.name)
                    break
        return children


class OutputTests(CompilerCase):
    def test_run_uses_sealed_image(self):
        self.source('print("ready")\nprint(read_line(stdin, max=32))')
        with subprocess.Popen([QS, "run", "--no-cache"], cwd=self.work, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
            try:
                self.assertTrue(select.select([process.stdout], [], [], 5)[0])
                self.assertEqual(process.stdout.readline(), b"ready\n")
                children = child_processes(process.pid)
                self.assertEqual(len(children), 1)
                with open(f"/proc/{children[0]}/exe", "rb") as image:
                    seals = fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW | fcntl.F_SEAL_SEAL
                    self.assertEqual(fcntl.fcntl(image, fcntl.F_GET_SEALS) & seals, seals)
                    self.assertEqual(image.read(4), b"\x7fELF")
            finally:
                output, error = process.communicate(b"done\n", timeout=5)
            self.assertEqual((process.returncode, output, error), (0, b"done\n", b""))
        self.assertEqual(list(self.work.iterdir()), [self.path])

    def test_output_limit_preserves_existing_binary(self):
        self.source('print("original")')
        self.command("build", "--no-cache")
        image = self.work / "main"
        original = image.read_bytes()
        self.source('print("replacement")')

        def limit_output():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (70, 70))

        result = subprocess.run([QS, "build", "--no-cache"], cwd=self.work, preexec_fn=limit_output,
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b"cannot write", result.stderr)
        self.assertEqual(image.read_bytes(), original)
        self.assertEqual(list(self.work.glob("main.??????")), [])

    def test_output_rejects_aliases_and_nonregular_files(self):
        self.source('print(1)')
        output = self.work / "main"
        for make in [lambda: output.symlink_to(self.path), lambda: os.link(self.path, output),
                     lambda: os.mkfifo(output)]:
            make()
            self.assertIn(b"overwrite", self.command("build", status=1).stderr)
            self.assertEqual(self.path.read_text(), "print(1)")
            output.unlink()
        output.mkdir()
        self.assertIn(b"non-regular", self.command("build", status=1).stderr)
        self.assertTrue(output.is_dir())

    def test_failed_library_write_preserves_the_pair(self):
        options = ["build", "--no-cache", "--lib", "shared", "main.q", "-o", "libapp.so"]
        self.source("int version() { return 1 }")
        self.command(*options)
        image, header = self.work / "libapp.so", self.work / "libapp.h"
        old = image.read_bytes(), header.read_bytes()
        self.source("int update() { return 2 }")

        def limit_output():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (512, 512))

        result = subprocess.run([QS, *options], cwd=self.work, preexec_fn=limit_output,
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b"cannot write", result.stderr)
        self.assertEqual(old, (image.read_bytes(), header.read_bytes()))
        self.assertFalse(list(self.work.glob(".qs-*")))
        self.command(*options)
        self.assertIn("update", header.read_text())
        self.assertIn(b"update", image.read_bytes())

    def test_rollback_after_header_replacement(self):
        self.source("int version() { return 1 }")
        base = "a" * (os.pathconf(self.work, "PC_NAME_MAX") - 2)
        header = self.work / (base + ".h")
        for present in [False, True]:
            with self.subTest(existing=present):
                if present:
                    header.write_text("old header")
                    original = header.stat()
                result = self.command("build", "--no-cache", "--lib", "shared", "main.q",
                                      "-o", base + ".so", status=1)
                self.assertIn(b"cannot write", result.stderr)
                self.assertFalse(list(self.work.glob(".qs-*")))
                self.assertEqual(header.exists(), present)
                if present:
                    self.assertEqual(header.read_text(), "old header")
                    self.assertEqual(header.stat().st_ino, original.st_ino)

    def test_library_header_does_not_overwrite_input_or_follow_links(self):
        self.source("int answer() { return 42 }")
        header = self.work / "libanswer.h"
        for create in [lambda: header.symlink_to(self.path), lambda: os.link(self.path, header)]:
            create()
            error = self.command("build", "--lib", "archive", "main.q", "-o", "libanswer.a", status=1)
            self.assertIn(b"overwrite", error.stderr)
            self.assertEqual(self.path.read_text(), "int answer() { return 42 }")
            self.assertFalse((self.work / "libanswer.a").exists())
            header.unlink()
