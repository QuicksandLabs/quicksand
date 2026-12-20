import json
import os
import subprocess

from support import CompilerCase, QS


ALPHA = "alpha() { return 17 }\n"
BETA = "beta() { return 28 }\n"
MAIN = '#from "alpha.q" import alpha\n#from "beta.q" import beta\nprint(alpha(), beta())\n'
NAMES = "select name, file from functions order by file, name"


class QueryStorage(CompilerCase):
    def setUp(self):
        super().setUp()
        self.alpha = self.work / "alpha.q"
        self.beta = self.work / "beta.q"
        self.alpha.write_text(ALPHA)
        self.beta.write_text(BETA)
        self.source(MAIN)

    def query(self, sql=NAMES, *options):
        return self.command("query", "--format=json", *options, sql).stdout

    def entries(self, kind):
        return {p: data for p in (self.work / "cache").rglob("*.bin")
                if (data := p.read_bytes())[32:36] == kind}

    def snapshot(self, source):
        files = [p for p, data in self.entries(b"QSIX").items() if source.encode() in data]
        self.assertEqual(len(files), 1)
        return files[0]

    def assert_no_update(self):
        result = self.command("query", "--no-update", NAMES, status=1)
        self.assertIn(b"no saved query index", result.stderr)

    def test_replaces_only_changed_facts(self):
        cold = self.query(NAMES, "--no-cache")
        self.assertEqual(self.entries(b"QSPK"), {})
        self.assertEqual(self.entries(b"QSIX"), {})
        self.assertEqual(self.query(), cold)
        self.assertEqual(len(self.entries(b"QSPK")), 1)
        self.assertEqual(len(self.entries(b"QSIX")), 3)
        unchanged = self.snapshot(BETA)
        identity = unchanged.stat()
        self.alpha.write_text(ALPHA.replace("17", "18"))
        self.query(NAMES, "-j4")
        self.assertEqual(self.snapshot(BETA), unchanged)
        self.assertEqual(unchanged.stat().st_ino, identity.st_ino)
        self.assertEqual(unchanged.stat().st_mtime_ns, identity.st_mtime_ns)
        self.assertTrue(self.snapshot(self.alpha.read_text()).exists())
        for table in ["files", "calls", "functions", "exprs", "effects", "instances", "refs", "checks"]:
            sql = f"select * from {table}"
            self.assertEqual(self.query(sql, "--no-update"), self.query(sql, "--no-cache"))

    def test_damaged_parts_manifest_and_substitution_fail_closed(self):
        expected = self.query()
        alpha = self.snapshot(ALPHA)
        beta = self.snapshot(BETA)
        package, = self.entries(b"QSPK")
        for target in [alpha, beta, package]:
            saved = target.read_bytes()
            damaged = bytearray(saved)
            damaged[len(damaged) // 2] ^= 0x20
            alternate = beta.read_bytes() if target != beta else alpha.read_bytes()
            for content in [None, b"", saved[:64], damaged, saved + b"X", alternate]:
                with self.subTest(file=target, length=len(content or b"")):
                    if content is None:
                        target.unlink()
                    else:
                        target.write_bytes(content)
                    self.assert_no_update()
                    self.assertEqual(self.query(), expected)
                    self.assertEqual(self.query(NAMES, "--no-update"), expected)
                    self.assertEqual(target.read_bytes(), saved)

    def test_fragment_symlink_does_not_redirect_reads_or_publication(self):
        expected = self.query()
        beta = self.snapshot(BETA)
        outside = self.work / "unrelated"
        outside.write_bytes(b"leave intact")
        beta.unlink()
        beta.symlink_to(outside)
        self.assert_no_update()
        self.assertEqual(self.query(), expected)
        self.assertEqual(outside.read_bytes(), b"leave intact")
        self.assertFalse(beta.is_symlink())
        self.assertEqual(self.query(NAMES, "--no-update"), expected)

    def test_diagnostics_replace_only_diagnostic_rows(self):
        good = self.query()
        files = {p: p.stat().st_ino for p in self.entries(b"QSIX")}
        for missing in ["missing_one", "missing_two"]:
            self.alpha.write_text(f"alpha() {{ return {missing} }}\n")
            self.assertEqual(self.query(), good)
            diagnostics = json.loads(self.query("select * from diagnostics", "--no-update"))
            self.assertEqual(len(diagnostics), 1)
            self.assertEqual(diagnostics[0]["kind"], "error")
            self.assertIn(missing, diagnostics[0]["message"])
            self.assertEqual(diagnostics[0]["file"], "alpha.q")
            self.assertEqual(files, {p: p.stat().st_ino for p in self.entries(b"QSIX")})
        self.alpha.write_text(ALPHA)
        self.assertEqual(self.query(), good)
        self.assertEqual(self.query("select * from diagnostics", "--no-update"), b"[]\n")

    def test_warning_policy_never_reuses_incompatible_index(self):
        self.alpha.write_text("unused() { return 1 }\n" + ALPHA)
        sql = "select kind, message from diagnostics"
        warning = self.query(sql)
        self.assertIn(b"warning", warning)
        strict = self.query(sql, "-Werror")
        self.assertIn(b"warnings treated as errors", strict)
        self.assertEqual(self.query(sql, "--no-update"), warning)
        self.assertEqual(self.query(sql, "--no-update", "-Werror"), strict)
        self.assertEqual(self.query(sql, "--no-cache", "-Werror"), strict)
        self.assertEqual(self.query(sql), warning)

    def test_layout_transitions_after_import_removal_and_addition(self):
        for source in [MAIN, "print(42)\n", MAIN.splitlines()[0] + "\nprint(alpha())\n", MAIN]:
            self.source(source)
            expected = self.query(NAMES, "--no-cache")
            self.assertEqual(self.query(), expected)
            self.assertEqual(self.query(NAMES, "--no-update"), expected)
        self.command("cache", "clean")
        self.assert_no_update()

    def test_unaligned_column_blocks_and_nullable_cross_file_rows(self):
        imports = []
        calls = []
        for prefix, count in [("left", 63), ("middle", 65), ("right", 67)]:
            body = "\n".join(f"{prefix}{j}(int x) {{ return x + {j} }}" for j in range(count))
            body += f'\nexample "{prefix} demo" {{ assert {prefix}{count - 1}(1) == {count} }}\n'
            body += f'test "{prefix} test" {{ assert {prefix}0(1) == 1 }}\n'
            (self.work / f"{prefix}.q").write_text(body)
            imports.append(f'#from "{prefix}.q" import {prefix}0')
            calls.append(f"{prefix}0(1)")
        self.source("\n".join(imports) + "\nprint(" + ", ".join(calls) + ")\n")
        self.query(NAMES, "-j4")
        self.assertEqual(len(self.entries(b"QSIX")), 4)
        for table in ["files", "functions", "instances", "calls", "checks", "effects", "tests",
                      "coverage", "refs", "exprs", "flows", "diagnostics"]:
            with self.subTest(table=table):
                sql = f"select * from {table}"
                clean = self.query(sql, "-j1", "--no-cache")
                self.assertEqual(self.query(sql, "-j4", "--no-update"), clean)
                self.assertEqual(self.query(sql, "-j1"), clean)

    def test_parallel_parts_and_shared_cache_readers(self):
        imports = []
        calls = []
        for i in range(35):
            name = f"m{i:02}"
            (self.work / f"{name}.q").write_text(f"{name}() {{ return {i} }}\n")
            imports.append(f'#from "{name}.q" import {name}')
            calls.append(f"print({name}())")
        self.source("\n".join(imports + calls))
        sql = "select * from calls order by file, line, column"
        expected = self.query(sql, "--no-cache", "-j1")
        self.assertEqual(self.query(sql, "-j4"), expected)
        self.assertEqual(len(self.entries(b"QSIX")), 36)
        env = dict(os.environ, XDG_CACHE_HOME=str(self.work / "cache"), XDG_STATE_HOME=str(self.work / "state"))
        processes = [
            subprocess.Popen([QS, "query", "--format=json", f"-j{j}", sql], cwd=self.work, env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            for j in [1, 2, 3, 4]
        ]
        try:
            for child in processes:
                output, errors = child.communicate(timeout=20)
                self.assertEqual(child.returncode, 0, errors)
                self.assertNotIn(b"Sanitizer", errors)
                self.assertEqual(output, expected)
        finally:
            for child in processes:
                if child.poll() is None:
                    child.kill()
                    child.communicate()
        self.assertEqual(self.query(sql, "--no-update", "-j4"), expected)

    def test_answers_include_statement_parameters_format_and_profile(self):
        sql = "select file, name from functions where name = $1"
        calls = [
            ("--format=json", sql, "alpha"),
            ("--format=json", sql, "beta"),
            ("--format=json", sql.replace("file, name", "name, file"), "alpha"),
            ("--format=csv", sql, "alpha"),
            ("--format=text", sql, "alpha"),
            ("--target=v1", "--format=json", sql, "alpha"),
        ]
        for i, args in enumerate(calls):
            with self.subTest(args=args):
                expected = self.command("query", "--no-cache", *args).stdout
                first = self.command("query", *args).stdout
                self.assertEqual(first, expected)
                files = {p: p.stat().st_ino for p in self.entries(b"QSQR")}
                self.assertEqual(len(files), i + 1)
                self.assertEqual(self.command("query", *args).stdout, expected)
                self.assertEqual(self.command("query", "--no-update", *args).stdout, expected)
                self.assertEqual(files, {p: p.stat().st_ino for p in self.entries(b"QSQR")})

    def test_answers_are_bound_to_the_checked_snapshot(self):
        sql = "select path, hash from files order by path"
        good = self.query(sql)
        self.alpha.write_text(ALPHA.replace("17", "91"))
        self.assertEqual(self.query(sql, "--no-update"), good)
        fresh = self.query(sql, "--no-cache")
        self.assertNotEqual(fresh, good)
        self.assertEqual(self.query(sql), fresh)
        self.assertEqual(self.query(sql), fresh)
        self.assertEqual(len(self.entries(b"QSQR")), 2)
        self.assertEqual(self.query("select kind from diagnostics"), b"[]\n")
        self.alpha.write_text("alpha() { missing }\n")
        self.assertEqual(json.loads(self.query("select kind from diagnostics")), [{"kind": "error"}])
        self.assertEqual(self.query(sql), fresh)
        self.alpha.write_text(ALPHA)
        self.assertEqual(self.query(sql), good)
        self.assertEqual(self.query("select kind from diagnostics"), b"[]\n")

    def test_answers_reject_damage_and_do_not_persist_nonproject_queries(self):
        self.assertEqual(self.query("select 1 as value"), b'[{"value":1}]\n')
        self.assertFalse(self.entries(b"QSQR"))
        self.query(NAMES, "--no-update")
        self.assertFalse(self.entries(b"QSQR"))
        expected = self.query()
        answer, = self.entries(b"QSQR")
        original = answer.read_bytes()
        damaged = bytearray(original)
        damaged[-2] ^= 1
        for content in [b"", original[:40], damaged, self.snapshot(ALPHA).read_bytes()]:
            with self.subTest(length=len(content)):
                answer.write_bytes(content)
                self.assertEqual(self.query(), expected)
                self.assertEqual(answer.read_bytes(), original)
        large = "select '" + "v" * 96000 + "' as payload from files"
        self.assertGreater(len(self.query(large)), 256 << 10)
        self.assertEqual(self.entries(b"QSQR"), {answer: original})
        self.command("cache", "clean")
        self.assertFalse(self.entries(b"QSQR"))
