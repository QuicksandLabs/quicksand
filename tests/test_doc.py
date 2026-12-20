import html
import os
from html.parser import HTMLParser

from support import CompilerCase
from test_examples import CLAMP


class Tags(HTMLParser):
    def __init__(self, data):
        super().__init__()
        self.ids = []
        self.tags = []
        self.links = []
        self.feed(data)
        self.close()

    def handle_starttag(self, tag, attrs):
        self.tags.append(tag)
        for key, value in attrs:
            if key == "id":
                self.ids.append(value)
            if key == "href":
                self.links.append(value)


class Documentation(CompilerCase):
    def generate(self, body, *args, output="docs"):
        self.source(body)
        result = self.command("doc", *args)
        self.assertEqual(result.stdout, b"")
        self.assertFalse((self.work / "main").exists())
        pages = self.work / output
        files = sorted(path.name for path in pages.iterdir())
        names = ["index.html"] + [f"module-{i}.html" for i in range(1, len(files))]
        self.assertEqual(sorted(names), files)
        texts = []
        for name in names:
            text = (pages / name).read_text()
            self.assertIn("default-src 'none'", text)
            tags = Tags(text)
            self.assertNotIn("script", tags.tags)
            self.assertNotIn("img", tags.tags)
            self.assertEqual(len(tags.ids), len(set(tags.ids)))
            self.assertEqual(tags.links, ["index.html"] if texts else names[1:])
            texts.append(text)
        self.assertNotIn(str(self.work), "".join(texts))
        return texts

    def test_collects_doc_comments_examples_and_signatures_without_execution(self):
        text = '/// Limit the input.\n/// Supports low and high ends.\n' + CLAMP.replace(
            'test "ordinary"', '/// Return a value.\nvalue() { return 7 }\n'
                              'example "inert" { panic("must not execute") }\ntest "ordinary"')
        text = text.replace('print("normal")', 'panic("must never run")')
        index, page = self.generate(text)
        self.assertIn("main.q", index)
        self.assertIn("Limit the input.\nSupports low and high ends.", page)
        self.assertIn("clamp(int x, int low, int high) -> int", html.unescape(page))
        self.assertIn("value() -> int", html.unescape(page))
        self.assertNotIn("must never run", page)
        self.assertNotIn("ordinary", page)
        self.assertNotIn("if x", page)
        self.assertLess(page.index("clamping a value"), page.index("clamping and checking"))
        self.assertLess(page.index("clamping and checking"), page.index("Return a value."))
        self.assertLess(page.index("Return a value."), page.index("must not execute"))

    def test_utf8_crlf_and_raw_html_are_rendered_as_text(self):
        source = """/// Not attached

/// Café <script>alert('x')</script> & "here"
  ///Indented line
show() { return 1 }
/// Above example
example "<img src=x>" { print("</code><script>", show()) }
"""
        _, page = self.generate(source.replace("\n", "\r\n"), self.path, "--out", "reference", output="reference")
        self.assertNotIn("Not attached", page)
        self.assertIn("Above example", page)
        self.assertIn("Café &lt;script&gt;", page)
        self.assertIn("&#39;x&#39;", page)
        self.assertIn("&amp; &quot;here&quot;\nIndented line", page)
        self.assertIn("&lt;img src=x&gt;", page)
        self.assertIn("&lt;/code&gt;&lt;script&gt;", page)

    def test_inferred_variants_and_reason_types(self):
        _, page = self.generate("""choose(int x) {
    if x == 0 { return none }
    if x < 0 { return err("negative") }
    return x + 1
}
log(int x) { print(x) }
maybe(int x) { return floordiv(10, x) }
""")
        text = html.unescape(page)
        self.assertIn("choose(int x) -> int none err(str) panic(IntegerOverflow)", text)
        self.assertIn("log(int x) -> void err(WriteFailed)", text)
        self.assertIn("DivisionByZero", text)

    def test_generic_and_nested_list_signatures(self):
        _, page = self.generate("""generic T
T id(T x) { return x }
example "integer" { assert id(3) == 3 }
example "boolean" { assert id(true) }
example "nested" { print(id([[1, 2], [3]])) }
generic T
unused(T a) { return a }
""")
        text = html.unescape(page)
        self.assertIn("id(int x) -> int", text)
        self.assertIn("id(bool x) -> bool", text)
        self.assertIn("id(list(list(int)) x) -> list(list(int))", text)
        self.assertIn("No concrete signature inferred.", page)

    def test_methods_fields_constructors_operators_and_private_exclusion(self):
        _, page = self.generate("""/// A number.
class Value {
    /// Numeric value.
    int n
    example "field" { assert Value(3).n == 3 }
    /// Not public.
    private str secret
    /// Initialize.
    Value(int value) { n = value; secret = "private" }
    /// Addition.
    operator +(int k) { return Value(n + k) }
    example "addition" { assert (Value(2) + 3).n == 5 }
    plus(int k) { return n + k }
    private hidden() { return secret }
}
example "adding" { assert Value(2).plus(2) == 4 }
private secret_name() { return 7 }
example "hidden" { print(secret_name()) }
_private() { return 2 }
private struct Secret { int x }
""")
        text = html.unescape(page)
        self.assertIn("Value.n", text)
        self.assertIn("Numeric value.", text)
        self.assertIn("Value.plus(int k) -> int", text)
        self.assertIn("Value(int value) -> Value", text)
        self.assertNotIn("Value.Value", text)
        self.assertIn("Value.add(int k) -> Value", text)
        self.assertNotIn("this", text)
        self.assertIn("operator +(int k)", text)
        for hidden in ["secret", "hidden", "_private", "Not public.", "Secret"]:
            self.assertNotIn(hidden, page)
        self.assertLess(page.index("Numeric value."), page.index("field"))
        self.assertLess(page.index("field"), page.index("Initialize."))
        self.assertLess(page.index("Addition."), page.index("addition"))
        self.assertLess(page.index("addition"), page.index("Value.plus"))

    def test_alias_union_and_interface_members(self):
        _, page = self.generate("""/// Count values
type Count = int
union Choice {
    /// Selected
    Val(int n)
    private Hidden
    Public(private int internal)
}
interface Named {
    /// The name
    str name
    int read()
}
""")
        self.assertIn("type Count = int", page)
        self.assertIn("Choice.Val", page)
        self.assertIn("Selected", page)
        self.assertIn("Val(int n)", page)
        self.assertIn("Choice.Public", page)
        self.assertNotIn("Hidden", page)
        self.assertNotIn("internal", page)
        self.assertIn("Named.name", page)
        self.assertIn("The name", page)
        self.assertIn("int read()", page)

    def test_distinct_module_pages_are_deterministic_and_relative(self):
        body = '#from "helper.q" import answer\nprint(answer())\n'
        helper = self.work / "helper.q"
        helper.write_text('/// Public answer\nanswer() { return 42 }\nexample "show" { print(answer()) }')
        first = self.generate(body, "-j1")
        second = self.generate(body, "-j4", "-o", "other", output="other")
        self.assertEqual(first, second)
        index, helpers, entry = first
        self.assertLess(index.index("helper.q"), index.index("main.q"))
        self.assertIn("Public answer", helpers)
        self.assertIn("show", helpers)
        self.assertNotIn("Public answer", entry)

    def test_unsafe_output_or_ill_typed_source_publishes_nothing(self):
        self.source(CLAMP)
        output = self.work / "docs"
        output.mkdir()
        existing = output / "index.html"
        existing.write_text("preserve")
        linked = self.work / "linked"
        os.symlink(output, linked)
        for target in ["docs", "linked", ".", "main.q", "missing/output"]:
            with self.subTest(target=target):
                self.command("doc", "-o", target, status=1)
                self.assertEqual(existing.read_text(), "preserve")
                self.assertEqual(self.path.read_text(), CLAMP)
                self.assertFalse(list(self.work.glob(".qs-*")))
        self.source('f() {}\nexample "invalid" { print(missing) }')
        self.command("doc", "-o", "rejected", status=1)
        self.assertFalse((self.work / "rejected").exists())

    def test_many_declarations_and_examples_remain_attached(self):
        source = "\n".join(f'/// item number {j}\nf{j}() {{ return {j} }}\n'
                           f'example "demo{j}" {{ assert f{j}() == {j} }}' for j in range(192))
        _, page = self.generate(source)
        self.assertEqual(page.count("<section "), 192)
        parts = page.split("<section ")[1:]
        for j, part in enumerate(parts):
            self.assertIn(f"item number {j}</pre>", part)
            self.assertIn(f"<h3>demo{j}</h3>", part)
