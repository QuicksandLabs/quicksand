import json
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

    def native_text_symbols(self, helper):
        # Native whole-text kernels have distinct statically selected unique
        # and legacy shared entry points. Tests of the typed ABI accept either;
        # ownership tests assert the unique symbols directly.
        if isinstance(helper, str):
            helper = helper.encode()
        mapping = {
            b"rt_drop_whole_text": b"rt_drop_unique_whole_text",
            b"rt_move_whole_text": b"rt_move_unique_whole_text",
            b"rt_leave_owned": b"rt_leave_unique_owned",
            b"rt_leave_whole_plain": b"rt_release_unique_whole_frame",
        }
        name = helper.lstrip(b"<").rstrip(b">")
        variant = mapping.get(name, name.replace(b"rt_", b"rt_unique_", 1))
        return (helper, helper.replace(name, variant, 1))

    def assertTextHelper(self, helper, listing):
        names = self.native_text_symbols(helper)
        self.assertTrue(any(name in listing for name in names), f"missing native text helper {names!r}")
        if b"rt_leave_whole_plain" in helper and names[0] not in listing:
            self.assertIn(b"<rt_leave_plain>", listing)

    def assertNoTextHelper(self, helper, listing):
        self.assertFalse(any(name in listing for name in self.native_text_symbols(helper)),
                         f"unexpected native text helper {helper!r}")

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
        if status == 0 and os.environ.get("QS_PRINCIPAL_TEST_REPORT_DIR"):
            self._principal_test_report(args, env, result)
        return result

    def _principal_test_report(self, args, env, original):
        # Optional independent analysis replay; leave the original command
        # and its cache, output, and execution semantics untouched.
        commands = {"run", "build", "check", "test", "lower", "sim", "fuzz", "cover"}
        if not args or args[0] not in commands:
            return
        options = tuple(map(str, args))
        self._principal_report_number = getattr(self, "_principal_report_number", 0) + 1
        def normalize(text):
            return text.replace(str(self.work) + "/", "<test>/").replace(str(ROOT) + "/", "")
        report = {
            "case": f"{self.id()}#{self._principal_report_number}",
            "args": [normalize(arg) for arg in options],
        }
        incompatible = ("--no-type-seed", "--principal", "--forms", "--replay", "--patch",
                        "--interleave", "--diff")
        if any(option == flag or option.startswith(flag + "=")
               for option in options for flag in incompatible):
            report["skipped"] = "comparison, replay, or alternate report mode"
        else:
            compiled = original if "--inference-all" in options else None
            if compiled is None:
                audit = [arg for arg in options if arg != "--inference"] + ["--inference-all"]
                try:
                    compiled = subprocess.run([QS, *audit], capture_output=True, cwd=self.work,
                                              timeout=30, env=env)
                except subprocess.TimeoutExpired:
                    report["error"] = "analysis replay timed out"
            if compiled is not None:
                report["status"] = compiled.returncode
                report["stdout"] = normalize(compiled.stdout.decode(errors="replace"))
                report["stderr"] = normalize(compiled.stderr.decode(errors="replace"))
                if compiled.returncode == 0 and "qs: no affected workspace members" in report["stderr"]:
                    report["skipped"] = "no affected workspace members"
        path = Path(os.environ["QS_PRINCIPAL_TEST_REPORT_DIR"]) / f"{os.getpid()}.jsonl"
        with path.open("a", encoding="utf-8") as stream:
            stream.write(json.dumps(report, ensure_ascii=False) + "\n")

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
