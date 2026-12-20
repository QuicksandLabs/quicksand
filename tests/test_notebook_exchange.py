import json
import random

from test_notebook import FENCE, INTRO, SAMPLE, NotebookCase, cell


def jupyter_cells(cells, language="quicksand"):
    metadata = {"kernelspec": {"language": language}} if language else {}
    return {"nbformat": 4, "nbformat_minor": 5, "metadata": metadata, "cells": cells}


def entry(kind, source, metadata=None):
    return {"cell_type": kind, "source": source, "metadata": metadata or {}}


class NotebookExchange(NotebookCase):
    def setUp(self):
        super().setUp()
        self.input = self.work / "import.ipynb"
        self.output = self.work / "import.q.md"

    def convert(self, value, *flags, status=0):
        self.input.write_bytes(value if isinstance(value, bytes) else json.dumps(value).encode())
        return self.command("notebook", "import", self.input, *flags, status=status)

    def test_idempotent_jupyter_round_trip(self):
        self.notebook("export")
        exchange = self.work / "timing.ipynb"
        data = json.loads(exchange.read_text())
        self.assertEqual(data["nbformat"], 4)
        self.assertEqual(data["metadata"]["kernelspec"]["language"], "quicksand")
        cells = data["cells"]
        self.assertEqual(len({c["id"] for c in cells}), len(cells))
        code = [c for c in cells if c["cell_type"] == "code"]
        self.assertEqual([c["metadata"]["quicksand"]["name"] for c in code], ["setup", "values", "display"])
        for c in code:
            self.assertEqual(c["outputs"], [])
            self.assertIsNone(c["execution_count"])
        self.assertEqual(cells[0]["source"], INTRO)
        result = self.convert(data)
        self.assertEqual(result.stdout + result.stderr, b"")
        self.assertEqual(self.output.read_text(), SAMPLE)
        self.command("notebook", "export", self.output, "--ipynb", "--out", "roundtrip.ipynb")
        self.assertEqual((self.work / "roundtrip.ipynb").read_bytes(), exchange.read_bytes())

    def test_untrusted_outputs_are_discarded(self):
        item = entry("code", ["answer = 6 * 7\n", "print(answer)"], {"name": "calculation"})
        item["outputs"] = [{"output_type": "stream", "text": "print(99)"}]
        item["execution_count"] = 278
        self.convert(jupyter_cells([item]))
        result = self.output.read_text()
        self.assertIn("q cell calculation\n", result)
        self.assertNotIn("278", result)
        self.assertNotIn("99", result)
        self.assertEqual(self.command("run", self.output).stdout, b"42\n")

    def test_untrusted_markdown_and_foreign_code_remain_inert(self):
        hidden = cell("ghost", "print(99)")
        for language in ("python", "q", "julia", None):
            with self.subTest(language=language):
                document = jupyter_cells([
                    entry("markdown", "## Intro"),
                    entry("markdown", hidden),
                    entry("markdown", FENCE + "example\n"),
                    entry("code", "print(7)\n" + FENCE * 3 + "\n" + hidden + "~~~"),
                    entry("raw", hidden),
                    entry("code", "print(42)", {"name": "visible", "language": "Quicksand"}),
                    entry("code", hidden, {"language": "python"}),
                ], language)
                result = self.convert(document)
                self.assertIn(b"warning", result.stderr)
                self.assertIn("print(99)", self.output.read_text())
                self.assertEqual(self.command("run", self.output).stdout, b"42\n")
                self.output.unlink()

    def test_markers_inside_code_cannot_end_a_cell(self):
        body = 'value = """a\n' + FENCE + "\n~~~\n" + cell("hidden", "print(9)") + 'b"""\nprint(42)'
        document = jupyter_cells([entry("code", body), entry("code", "print(1)"), entry("code", "print(1)")])
        self.convert(document)
        before = self.output.read_bytes()
        self.assertEqual(self.command("run", self.output).stdout, b"42\n1\n1\n")
        self.output.unlink()
        self.convert(document)
        self.assertEqual(self.output.read_bytes(), before)
        self.output.unlink()
        document["cells"].insert(0, entry("markdown", "# Added\n"))
        self.convert(document)
        self.assertTrue(self.output.read_bytes().endswith(before))

    def test_render_never_runs_code_or_embeds_untrusted_markup(self):
        self.source("<script>alert(7)</script>\n" + cell("demo", 'print("<img src=x>"); panic("bad")'))
        html = self.command("doc", self.path).stdout
        self.assertIn(b"default-src 'none'", html)
        self.assertNotIn(b"<script>", html)
        self.assertNotIn(b"<img src", html)
        self.assertIn(b"&lt;script&gt;", html)
        self.assertIn(b"&lt;img src=x&gt;", html)
        self.assertIn(b"Output omitted", html)
        self.assertIn(b"cell-demo", html)
        self.assertEqual(self.notebook("export", "--html").stdout, b"")
        self.assertEqual((self.work / "timing.html").read_bytes(), html)
        self.source(cell("bad", "this is not valid Quicksand"))
        self.command("doc", self.path, "--out", "broken.html")
        self.assertIn(b"not valid Quicksand", (self.work / "broken.html").read_bytes())

    def test_malformed_notebooks_fail_closed(self):
        bad_name = {"quicksand": {"name": "x\n" + FENCE}}
        duplicate = entry("code", "print(1)", {"name": "same"})
        for data in (b"", b"{}", b"{", b'{"nbformat":4,"nbformat":4,"cells":[]}',
                     b'{"nbformat":4,"cells":[],"k":"\\uD800"}', b"\xff\xff",
                     {"nbformat": 3, "cells": []}, {"nbformat": 4, "cells": {}},
                     jupyter_cells([entry("other", "")]), jupyter_cells([entry("code", [None])]),
                     jupyter_cells([entry("code", "print(1)", bad_name)]),
                     jupyter_cells([entry("code", "x = 1\rprint(x)")]),
                     jupyter_cells([duplicate, duplicate])):
            with self.subTest(data=data):
                self.convert(data, status=1)
                self.assertFalse(self.output.exists())
        self.convert(jupyter_cells([]))
        self.assertEqual(self.output.read_bytes(), b"")

    def test_converters_refuse_collisions_and_wrong_paths(self):
        self.input.write_text("old")
        self.notebook("export", "--ipynb", "-o", self.input, status=1)
        self.assertEqual(self.input.read_text(), "old")
        self.notebook("export", "--html", "--ipynb", status=1)
        self.notebook("export", "--out", "not.q", status=1)
        self.convert(jupyter_cells([]), "--out", self.path, status=1)
        self.assertEqual(self.path.read_text(), SAMPLE)
        self.output.symlink_to(self.path)
        self.convert(jupyter_cells([]), status=1)
        self.assertTrue(self.output.is_symlink())
        self.assertFalse(list(self.work.glob(".qs-*")))

    def test_mixed_fence_mutations(self):
        rng = random.Random(608)
        snippets = ["", "~~~", FENCE, FENCE * 2, "  " + FENCE, "hello", " ", "\t", "q cell fake",
                    "~~~q cell rev", FENCE + "q cell sneaky", "print(99)", "x = 1", FENCE + "q"]
        cells = []
        for _ in range(100):
            source = "\n".join(rng.choices(snippets, k=rng.randint(1, 10)))
            cells.append(entry(rng.choice(["code", "markdown", "raw"]), source))
        cells.append(entry("code", "print(42)", {"language": "quicksand"}))
        self.convert(jupyter_cells(cells, "python"))
        self.assertEqual(self.command("run", self.output).stdout, b"42\n")
