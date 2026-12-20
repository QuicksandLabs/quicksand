import json
import os
import subprocess

from support import CompilerCase


FENCE = chr(96) * 3


def cell(name, body, marker=FENCE):
    return f"{marker}q cell {name}\n{body}\n{marker}\n"


SETUP = """double_it(int x){return x*2}
test "works" { assert double_it(2) == 4; print("tested") }"""
INTRO = f"# Intro with café and 你好\n{FENCE}q\nprint(missing)\n{FENCE}\n\n"
SAMPLE = INTRO + cell("setup", SETUP) + "\nText\n" + cell("values", "value=double_it(21)") + \
         "\n" + cell("display", "print(value)")


class NotebookCase(CompilerCase):
    def setUp(self):
        super().setUp()
        self.path = self.work / "timing.q.md"
        self.source(SAMPLE)

    def query(self, sql, *flags):
        return json.loads(self.command("query", "--file", self.path, "--format", "json", *flags, sql).stdout)

    def notebook(self, action, *args, status=0):
        return self.command("notebook", action, self.path, *args, status=status)


class NotebookCompiler(NotebookCase):
    def test_check_build_test_and_run(self):
        self.assertEqual(self.command("check", self.path).stdout, b"")
        self.command("build", self.path)
        output = self.work / "timing"
        self.assertTrue(os.access(output, os.X_OK))
        self.assertEqual(subprocess.check_output([output], timeout=5), b"42\n")
        self.assertEqual(self.command("run", self.path).stdout, b"42\n")
        tests = self.command("test", self.path)
        self.assertEqual(tests.stdout, b"tested\nPASS works\n")

    def test_fresh_executes_tests_before_main(self):
        for flags in [("--fresh",), (), ("--no-cache", "--target=v1")]:
            result = self.notebook("run", *flags)
            self.assertEqual(result.stdout, b"tested\nPASS works\n42\n")
        self.assertEqual(self.command("run", self.path).stdout, b"42\n")
        self.assertEqual(self.command("test", self.path).stdout, b"tested\nPASS works\n")
        self.source(SAMPLE.replace("== 4", "== 5"))
        failed = self.notebook("run", "--fresh", status=1)
        self.assertNotIn(b"42", failed.stdout)
        self.assertIn(b"FAIL", failed.stdout + failed.stderr)
        self.source(SAMPLE + cell("failure", "assert false"))
        failed = self.notebook("run", "--fresh", status=1)
        self.assertIn(b"panic at line", failed.stderr)
        self.source(cell("failure", 'err("bad")'))
        failed = self.notebook("run", "--fresh", status=1)
        self.assertIn(b"bad", failed.stderr)

    def test_complete_declarations_share_scope(self):
        (self.work / "helpers.q").write_text("value(){return 17}\n")
        self.source(cell("imported", '#import "helpers.q" as lib') +
                    cell("shape", "struct Box { int n }") +
                    cell("start", "main() { print(box_it(lib.value())) }") +
                    cell("definition", "box_it(int n) { return Box(n) }"))
        self.assertEqual(self.notebook("run", "--fresh").stdout, b"Box(n=17)\n")
        self.source(cell("start", "main() { print(2) }") + cell("statement", "print(1)"))
        self.command("check", self.path, status=1)
        self.source(cell("too_early", "print(x)") + cell("later", "x=5"))
        error = self.command("check", self.path, status=1)
        self.assertIn(b"cell too_early", error.stderr)

    def test_fence_scanning(self):
        hidden = cell("hidden", "print(9)")
        examples = [
            FENCE * 2 + "markdown\n" + hidden + FENCE * 2 + "\n",
            "~~~python\n" + hidden + "~~~\n",
            "    " + hidden.replace("\n" + FENCE, "\n    " + FENCE),
            "\t" + hidden.replace("\n" + FENCE, "\n\t" + FENCE),
            FENCE + "q\nprint(9)\n" + FENCE + "\n",
            FENCE + "q cellular ignored\nprint(9)\n" + FENCE + "\n",
            "~~~q\n" + hidden + "~~~\n",
        ]
        for example in examples:
            with self.subTest(example=example):
                self.source(example + "   ~~~ q cell visible   \nprint(42)\n   ~~~~\n")
                self.assertEqual(self.command("run", self.path).stdout, b"42\n")
        self.source(INTRO)
        self.command("check", self.path)
        self.assertEqual(self.notebook("run", "--fresh").stdout, b"")
        self.command("build", self.path, status=1)

    def test_cell_syntax_and_boundaries(self):
        malformed = [
            cell("", "print(1)"), cell("x y", "print(1)"), cell("0x", "print(1)"),
            cell("a-b", "print(1)"), cell("é", "print(1)"),
            FENCE + "q cell\nprint(2)\n" + FENCE + "\n",
            cell("a", "print(1)") + cell("a", "print(2)", "~~~"),
            FENCE + "q cell start\nprint(1)\n~~~\n",
        ]
        pieces = [
            ("f()", "{ return 1 }"), ("if true {", "print(2) }"), ("print(", "42)"),
            ("x = 1 +", "2\nprint(x)"), ('print("a', 'b")'),
            ("/*", "*/"), ("print(1); x =", "42\nprint(x)"),
            ("struct Pair { int a", "int b }"), ("#import", "<stdio>"),
            ("private", "f() { return 1 }"), ("type Number =", "int"),
        ]
        malformed.extend(cell("a", a) + cell("b", b) for a, b in pieces)
        for content in malformed:
            with self.subTest(content=content):
                self.source(content)
                result = self.command("check", self.path, status=1)
                self.assertIn(b"timing.q.md:", result.stderr)
                self.assertEqual(self.path.read_text(), content)
                self.assertEqual(result.stdout, b"")

    def test_diagnostics_and_snapshot(self):
        self.source(INTRO + cell("bad", "print(missing)"))
        failure = self.command("check", self.path, status=1)
        self.assertIn(b"timing.q.md:7:7:", failure.stderr)
        self.assertIn(b"cell bad", failure.stderr)
        diagnostics = self.query("select kind,message,file,line from diagnostics")
        self.assertEqual(diagnostics[0]["line"], 7)
        self.assertIn("cell bad", diagnostics[0]["message"])
        self.source(cell("unused", "x=1"))
        first = self.command("check", self.path)
        self.assertIn(b"cell unused", first.stderr)
        self.assertEqual(self.command("check", self.path).stderr, first.stderr)
        self.command("check", self.path, "-Werror", status=1)

    def test_query_source_maps_and_cache(self):
        sql = "select name,ordinal,line,lines,span,content_hash from cells order by ordinal"
        rows = self.query(sql)
        self.assertEqual([(row["name"], row["ordinal"], row["line"], row["lines"]) for row in rows],
                         [("setup", 1, 7, 2), ("values", 2, 13, 1), ("display", 3, 17, 1)])
        for row in rows:
            start, end = map(int, row["span"].split("@")[1].split("-"))
            self.assertEqual(SAMPLE.encode()[start:end].count(b"\n"), row["lines"])
        self.assertEqual(self.query(sql, "--no-update"), rows)
        self.assertEqual(self.query("select name,cell,line from tests"), [{"name": "works", "cell": "setup", "line": 8}])
        self.assertEqual(self.query("select cell from coverage where name='double_it'"), [{"cell": "setup"}])
        self.source("\n\n" + SAMPLE)
        moved = self.query(sql)
        self.assertEqual(moved, self.query(sql, "--no-cache"))
        for old, new in zip(rows, moved):
            self.assertEqual(old["content_hash"], new["content_hash"])
            self.assertEqual(old["line"] + 2, new["line"])
        self.source(SAMPLE.replace("21", "20"))
        self.assertEqual(self.command("run", self.path).stdout, b"40\n")

    def test_format_final_comment_in_cell(self):
        self.source(INTRO + cell("a", "print(3) // last\n") + cell("b", "// another\n"))
        self.command("fmt", self.path)
        self.command("fmt", "--check", self.path)
        self.assertIn("print(3) // last\n" + FENCE, self.path.read_text())
        self.assertIn("// another\n" + FENCE, self.path.read_text())

    def test_format_round_trip(self):
        content = SAMPLE.replace("\n", "\r\n").rstrip("\r\n")
        self.source(content)
        self.command("fmt", "--check", self.path, status=1)
        self.command("fmt", self.path)
        formatted = self.path.read_bytes()
        self.assertTrue(formatted.startswith(INTRO.replace("\n", "\r\n").encode()))
        self.assertIn(b"value = double_it(21)\r\n", formatted)
        self.assertNotIn(b"\n", formatted.replace(b"\r\n", b""))
        self.assertTrue(formatted.endswith(FENCE.encode()))
        self.command("fmt", "--check", self.path)
        self.assertEqual(self.command("run", self.path).stdout, b"42\n")
        self.source(INTRO + cell("empty", "") + "trailing   ")
        self.command("fmt", self.path)
        self.assertTrue(self.path.read_text().startswith(INTRO))
        self.assertTrue(self.path.read_text().endswith("trailing   "))

    def test_tangle_preserves_line_numbers_and_offsets(self):
        self.notebook("tangle")
        text = self.work / "timing.q"
        source = self.path.read_bytes()
        generated = text.read_bytes()
        self.assertNotIn(b"Intro", generated)
        self.assertNotIn(b"missing", generated)
        mapping = json.loads((self.work / "timing.q.map").read_text())
        self.assertEqual(mapping["version"], 1)
        self.assertEqual(mapping["source"], "timing.q.md")
        self.assertEqual(mapping["generated"], "timing.q")
        self.assertEqual([item["name"] for item in mapping["cells"]], ["setup", "values", "display"])
        for item in mapping["cells"]:
            code = source[item["source_start"]:item["source_end"]]
            self.assertEqual(code, generated[item["generated_start"]:item["generated_end"]])
            self.assertEqual(generated[:item["generated_start"]].count(b"\n") + 1, item["line"])
        for action in ("test", "run"):
            self.assertEqual(self.command(action, text).stdout, self.command(action, self.path).stdout)
        self.notebook("tangle", "-o", 'alternate "x".q')
        self.assertEqual((self.work / 'alternate "x".q').read_bytes(), generated)
        self.notebook("tangle", "-o", "not.c", status=1)
        self.assertFalse((self.work / "not.c").exists())

    def test_tangle_pair_cannot_clobber(self):
        text = self.work / "timing.q"
        mapping = self.work / "timing.q.map"
        for first, second in ((text, mapping), (mapping, text)):
            first.write_text("original")
            self.notebook("tangle", status=1)
            self.assertEqual(first.read_text(), "original")
            self.assertFalse(second.exists())
            first.unlink()
            first.symlink_to(self.path)
            self.notebook("tangle", status=1)
            self.assertTrue(first.is_symlink())
            self.assertFalse(second.exists())
            first.unlink()
        self.assertEqual(self.path.read_text(), SAMPLE)
        self.assertFalse(list(self.work.glob(".qs-*")))
