from test_notebook import NotebookCase, cell


class NotebookDisplay(NotebookCase):
    def test_nested_list_rendering_keeps_leaf_types(self):
        self.source(cell("definitions", """#import <notebook>
list(list(int)) xs = [[1, 2], [], [3]]
list(list(utf16)) text = [["🍀", "漢字"], ["<x>"]]
""") + cell("display", """notebook.show(xs[::-1])
notebook.show(text)
"""))
        expected = "[[3], [], [1, 2]]\n[[🍀, 漢字], [&lt;x&gt;]]\n".encode()
        self.assertEqual(self.notebook("run", "--fresh").stdout, expected)
        self.assertEqual(self.notebook("run", "--cell", "display", "--allow", "io.write").stdout, expected)
        self.assertEqual(self.query("select distinct type from refs where name='text'"),
                         [{"type": "list(list(utf16))"}])

    def test_show_literals_records_and_strided_lists(self):
        self.source(cell("setup", """#import <notebook>
struct Point { int x; int y }
numbers = [1, 2, 3]
text = "hello"
""") + cell("show", """notebook.show(Point(1, 2))
notebook.show(numbers[::-1])
notebook.show(text[::-1])
notebook.show(false)
notebook.show(-3.5)
notebook.show(utf16("你好 👋"))
notebook.show([utf16("a"), utf16("b")])"""))
        expected = "Point(x=1, y=2)\n[3, 2, 1]\nolleh\nfalse\n-3.5\n你好 👋\n[a, b]\n".encode()
        for flags in [(), ("--target=v1",), ("--no-cache",)]:
            with self.subTest(flags=flags):
                self.assertEqual(self.notebook("run", *flags).stdout, expected)
        self.command("fmt", self.path)
        self.assertIn("#import <notebook>", self.path.read_text())
        self.assertEqual(self.command("run", self.path).stdout, expected)
        effects = self.query("select distinct effect from effects where function='main'")
        self.assertIn({"effect": "io.write"}, effects)

    def test_text_is_escaped(self):
        self.source(cell("display", r'''#from <notebook> import show
show("<script>\"a&b\"</script>")
show("line\n\t\r\0\u{1b} \u{202e}")
show("a\xffb")
'''))
        self.assertEqual(self.notebook("run", "--fresh").stdout.decode(),
                         "&lt;script&gt;&quot;a&amp;b&quot;&lt;/script&gt;\n"
                         "line\\n\\t\\r\\u0000\\u001b \\u202e\n"
                         "a�b\n")

    def test_display_budget_applies_to_whole_value_and_resets(self):
        text = "&" * 20000
        rows = ", ".join(map(str, range(102)))
        self.source(cell("display", f'''#import <notebook> as view
struct Row {{ str first; str second }}
view.show(Row("{text}", "{text}"))
view.show([{rows}])
view.show(7)
'''))
        result = self.command("run", self.path).stdout.splitlines(keepends=True)
        self.assertEqual(len(result), 3)
        self.assertLessEqual(len(result[0]), 65536)
        self.assertEqual(result[0].count(b"[truncated]"), 1)
        self.assertIn(b"&amp;", result[0])
        self.assertNotIn(b"second", result[0])
        self.assertIn(b"98, 99", result[1])
        self.assertNotIn(b"100", result[1])
        self.assertIn(b"[truncated]", result[1])
        self.assertEqual(result[2], b"7\n")

    def test_fresh_and_tangled_output_match(self):
        self.source(cell("init", "#import <notebook>") + cell("values", 'notebook.show("x < y")'))
        self.notebook("tangle")
        expected = self.command("run", "timing.q").stdout
        self.assertEqual(self.notebook("run", "--fresh").stdout, expected)
        self.assertEqual(expected, b"x &lt; y\n")

    def test_arity_and_namespace_rejections(self):
        for statement in ("notebook.show()", "notebook.show(1, 2)", "notebook.show(text=1)",
                          "notebook.print(1)", "notebook.read_line(stdin)"):
            with self.subTest(statement=statement):
                self.source(cell("bad", "#import <notebook>\n" + statement))
                result = self.command("check", self.path, status=1)
                self.assertIn(b"cell bad", result.stderr)
                self.assertEqual(result.stdout, b"")

    def test_private_data_is_not_displayable_across_modules(self):
        (self.work / "accounts.q").write_text("struct Account { private int id }\naccount() { return Account(3) }\n")
        self.source(cell("bad", '#import "accounts.q" as accounts\n#import <notebook>\n'
                               'notebook.show(accounts.account())'))
        result = self.command("run", self.path, status=1)
        self.assertIn(b"private field", result.stderr)
        self.assertEqual(result.stdout, b"")
