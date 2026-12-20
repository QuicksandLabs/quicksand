import contextlib
import io
import json
import subprocess
import unittest

from example_checks import Mismatch, directives, facts, instructions
from example_runner import DIRECTORY, OUTPUTS, compare, run
from support import CompilerCase


class ExampleCorpus(CompilerCase):
    def test_programs(self):
        paths = {p.relative_to(DIRECTORY).with_suffix("").as_posix(): p for p in DIRECTORY.rglob("*.q")}
        self.assertTrue(paths)
        self.assertFalse(set(OUTPUTS) - paths.keys())
        for name, path in sorted(paths.items()):
            with self.subTest(path=name):
                run(path)

    def test_record_is_stable_without_cache_or_at_worker_boundaries(self):
        self.source("inline int off(int n) { return n & 15 }\nslot(int n) { return off(n) }\nprint(slot(49))")
        self.command("build")
        expected = (self.work / "main").read_bytes()
        records = self.command("build", "--build-record", "-j1").stdout
        self.assertEqual(records, self.command("build", "--build-record", "--no-cache", "-j4").stdout)
        self.assertEqual(records, self.command("build", "--build-record").stdout)
        self.assertEqual((self.work / "main").read_bytes(), expected)
        rows = json.loads(records)
        self.assertTrue(any(r["value"] == "inlined main.q::off(int)" and r["line"] == 2 for r in rows))
        self.assertTrue(any(r["native"] and r["field"] == "machine code" for r in rows))
        self.assertIn(b"no changes", self.command("build", "--diff").stdout.lower())

    def test_record_json_escapes_source_and_file_names(self):
        name = 'a"b.q'
        (self.work / name).write_text('print("π")\ntest "an \\"example\\"" { assert true }')
        rows = json.loads(self.command("build", name, "--build-record", "--no-cache").stdout)
        self.assertTrue(any(row["file"] == name for row in rows))
        self.assertTrue(any('an "example"' in row["subject"] for row in rows))

    def test_record_options(self):
        self.source("print(1)")
        for option in ("--diff", "--asm", "--layout", "--build-record"):
            for args in ((option, "--build-record"), ("--build-record", option)):
                self.assertIn(b"--build-record", self.command("build", *args, status=1).stderr)
        self.command("check", "--build-record", status=1)
        self.assertFalse((self.work / "main").exists())

    def test_update_only_changes_output(self):
        text = '// TARGETS: x86-64\n// EXPECT: main: no alloc\nprint("hi")\n'
        self.source(text)
        output = self.path.with_suffix(".out")
        output.write_bytes(b"before\n")
        with self.assertRaisesRegex(Mismatch, "unexpected output"):
            run(self.path)
        report = io.StringIO()
        with contextlib.redirect_stdout(report):
            run(self.path, update=True)
        self.assertIn("-before", report.getvalue())
        self.assertIn("+hi", report.getvalue())
        self.assertEqual(output.read_bytes(), b"hi\n")
        self.assertEqual(text, self.path.read_text())
        self.assertEqual(set(self.work.iterdir()), {output, self.path})
        run(self.path)

    def test_invalid_expectations_block_update(self):
        self.source('// TARGETS: x86-64\n// EXPECT: main: effects(none)\nprint("side effect")')
        with self.assertRaisesRegex(Mismatch, "io.write"):
            run(self.path, update=True)
        self.assertFalse(self.path.with_suffix(".out").exists())

    def test_fixture_status_and_binary_output(self):
        for code, data in [(0, b"hello\x00\xfe"), (42, b"bye"), (1, b""), (0, b"EXIT: 1\n")]:
            result = subprocess.CompletedProcess([], code, stdout=data)
            with contextlib.redirect_stdout(io.StringIO()):
                compare(self.path, result, True)
            compare(self.path, result, False)
            result.returncode += 1
            with self.assertRaisesRegex(Mismatch, "exit status"):
                compare(self.path, result, False)

    def test_update_does_not_follow_symlink(self):
        self.source("print(3)")
        self.path.with_suffix(".out").symlink_to(self.path)
        with self.assertRaisesRegex(Mismatch, "symlink"):
            compare(self.path, subprocess.CompletedProcess([], 0, stdout=b"overwrite"), True)
        self.assertEqual(self.path.read_text(), "print(3)")

    def test_unavailable_target(self):
        self.source("// TARGETS: x86-64 avr\n// CHECK: ret\nprint(1)")
        with self.assertRaisesRegex(Mismatch, "avr"):
            run(self.path)

    def test_different_assembly_per_target(self):
        text = """// TARGETS: x86-64 aarch64 riscv64
// CHECK x86-64: syscall
// CHECK aarch64: svc
// CHECK riscv64: ecall
print("result")
"""
        self.source(text)
        self.path.with_suffix(".out").write_bytes(b"result\n")
        self.assertEqual(run(self.path)[0], {"x86-64", "aarch64", "riscv64"})
        self.source(text.replace("ecall", "syscall"))
        with self.assertRaisesRegex(Mismatch, "riscv64"):
            run(self.path)

    def test_each_named_target_needs_an_expectation(self):
        for text in [
            "// TARGETS: x86-64",
            "// TARGETS: x86-64\n// CHECK-FN: main",
            "// TARGETS: x86-64 aarch64\n// CHECK x86-64: ret",
            "// TARGETS: x86-64\n// CHECK aarch64: ret",
            "// TARGETS: x86-64\n// CHECK-WRONG: add",
            "// CHECK: ret",
            "// TARGETS: x86-64 x86-64\n// CHECK: ret",
            "// TARGETS: x86-64\n// TARGETS: x86-64\n// CHECK: ret",
        ]:
            with self.subTest(text=text), self.assertRaises(Mismatch):
                directives(text)

    def test_ignore_strings_and_nested_comments(self):
        source = r'''// TARGETS: x86-64
print("// CHECK-NOT: bad", '"')
print("""line
// CHECK: skipped
""")
print(f"""prefix {"// CHECK-NOT: bad"} {{
    // CHECK: skipped
}}""")
/* /* nested */
    // CHECK: skipped
*/
print("escaped \"// CHECK: bad") // CHECK: ret
'''
        targets, rules = directives(source)
        self.assertEqual(targets, ["x86-64"])
        self.assertEqual([(r.text, r.line) for r in rules], [("ret", 12)])

    def test_unreachable_or_missing_function_is_not_vacuous(self):
        self.source("unused() { return 1 }\nprint(1)")
        rows = json.loads(self.command("build", "--build-record").stdout)
        for name in ("unused", "missing"):
            rules = directives(f"// TARGETS: x86-64\n// EXPECT: {name}: no alloc")[1]
            with self.assertRaisesRegex(Mismatch, "no reachable"):
                facts(rules, rows)


class Expectations(unittest.TestCase):
    listing = """first:
00000010  90                                nop
00000011  90                                call 40 <helper>
count:
00000012  90                                mov eax, dword [rdi + 4]
00000013  90                                xor ecx, eax
00000014  90                                add eax, eax
00000015  90                                ret
last:
00000016  90                                call 40 <helper>
"""

    def check(self, *checks):
        source = "// TARGETS: x86-64\n" + "\n".join("// " + c for c in checks)
        instructions(directives(source)[1], self.listing)

    def test_scoped_capture_and_reference(self):
        self.check("CHECK-FN: count", "CHECK-NOT: {{call|bl|jal}}",
                   "CHECK x86-64: mov [[T:{{e[a-z]+}}]], dword [{{.*}}]",
                   "CHECK-NEXT: xor {{e[a-z]{2}}}, [[T]]", "CHECK: add [[X:e[a-z]+]], [[X]]",
                   "CHECK-NOT: call", "CHECK-FN: last", "CHECK: call")

    def test_check_not_only_applies_to_the_requested_interval(self):
        self.check("CHECK: nop", "CHECK: mov", "CHECK-NOT: call", "CHECK: ret")
        self.check("CHECK-FN: count", "CHECK-NOT: call")
        with self.assertRaisesRegex(Mismatch, "unexpected"):
            self.check("CHECK-FN: count", "CHECK: mov", "CHECK-NOT: add", "CHECK: ret")
        with self.assertRaisesRegex(Mismatch, "unexpected"):
            self.check("CHECK-FN: first", "CHECK-NOT: call", "CHECK-FN: count", "CHECK: ret")

    def test_failed_matches(self):
        for rules in [
            ["CHECK-FN: count", "CHECK: call"],
            ["CHECK: xor", "CHECK: mov"],
            ["CHECK-NEXT: ret"],
            ["CHECK: mov", "CHECK-NEXT: add"],
            ["CHECK: mov [[R:e[a-z]+]]", "CHECK-NEXT: xor [[R]]"],
            ["CHECK-FN: lost", "CHECK-NOT: call"],
            ["CHECK: [[missing]]"],
            ["CHECK: {{(}}"],
            ["CHECK: {{bad"],
            ["CHECK: [[T:x"],
            ["CHECK-NOT: [[R:.*]]"],
            ["CHECK: [[R:eax]]", "CHECK-FN: count", "CHECK: [[R]]"],
            ["CHECK: mov", "CHECK-NOT: call"],
        ]:
            with self.subTest(rules=rules), self.assertRaises(Mismatch):
                self.check(*rules)

    def outcomes(self, expectation):
        fields = {"reachable": "yes", "effects": "pure", "stack bound": "32 bytes", "frame": "16 bytes",
                  "check OutOfBounds #1": "proved", "check IntegerOverflow #1": "retained, handled",
                  "sequence #1": "view"}
        rows = [dict(subject="instance m.q::work(int)", field=k, value=v) for k, v in fields.items()]
        rules = directives("// TARGETS: x86-64\n// EXPECT: work: " + expectation)[1]
        return facts(rules, rows)

    def test_facts_are_measured_separately(self):
        self.assertFalse(self.outcomes("effects(none), no bounds check, overflow check, stack <= 32, frame <= 16, view"))
        for expected in ("no overflow check", "stack <= 31", "unknown", "waitfree", "inlined into main",
                         "no madeup check", "effects(", "no alloc,", "owner wrong"):
            with self.subTest(expected=expected), self.assertRaises(Mismatch):
                self.outcomes(expected)

    def test_improvements_are_reported(self):
        changes = self.outcomes("bounds check, alloc, effects(panic), copy")
        self.assertEqual(len(changes), 4)
        for expected, message in zip(("no bounds check", "no alloc", "effects(none)", "view"), changes):
            self.assertIn("improved", message)
            self.assertIn(expected, message)
