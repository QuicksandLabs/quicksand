import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
QS = Path(os.environ.get("QS", ROOT / "qs")).resolve()


class CompilerCase(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.work = Path(directory.name)
        self.path = self.work / "main.q"

    def source(self, text):
        self.path.write_bytes(text if isinstance(text, bytes) else text.encode())

    def native_entries(self, entries):
        image = (self.work / "main").read_bytes()
        phoff = struct.unpack_from("<Q", image, 32)[0]
        size, count = struct.unpack_from("<HH", image, 54)
        assembly = [".text", ".p2align 4", "unit:"]
        for name, address in entries.items():
            assembly += [f".globl {name}", f".set {name}, unit+{address}"]
        for j in range(count):
            kind, _, offset, address, _, length = struct.unpack_from("<IIQQQQ", image, phoff + j*size)
            if kind == 1:
                assembly += [f".org unit+{address}", f'.incbin "main", {offset}, {length}']
        assembly.append('.section .note.GNU-stack,"",@progbits')
        (self.work / "code.S").write_text("\n".join(assembly) + "\n")

    def command(self, *args, status=0, env=None, stdin=b""):
        env = dict(os.environ if env is None else env)
        env["XDG_CACHE_HOME"] = str(self.work / "cache")
        env["XDG_STATE_HOME"] = str(self.work / "state")
        result = subprocess.run(
            [QS, *args], input=stdin, capture_output=True, cwd=self.work,
            timeout=10, env=env
        )
        detail = (result.stderr + result.stdout)[:2000].decode(errors="replace")
        self.assertEqual(result.returncode, status, detail)
        self.assertNotIn(b"Sanitizer", result.stderr)
        self.assertNotIn(b"runtime error:", result.stderr)
        self.assertNotIn(b"storage imbalance", result.stderr)
        return result

    def output(self, text, expected):
        self.source(text)
        result = self.command("run")
        self.assertEqual(result.stdout.decode(), expected, result.stderr.decode())

    def reject(self, text, message):
        self.source(text)
        result = self.command("build", status=1)
        self.assertIn(message, result.stderr.decode())
        self.assertFalse((self.work / "main").exists())

    def fails(self, text, reason, tag="panic"):
        self.source(text)
        result = self.command("run", status=1)
        self.assertIn(f"{tag} at line", result.stderr.decode())
        self.assertIn(reason, result.stderr.decode())
        self.assertNotIn(b"signal", result.stderr)
