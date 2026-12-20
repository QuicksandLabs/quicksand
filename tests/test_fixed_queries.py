import html
import json

from support import CompilerCase


SIZES = """generic N
width(str[N] item) { return N }
generic T, N
size(T xs[N]) { return N }
test "sizes" {
    assert width("hi") == 2
    assert width("blue") == 4
    assert size([1,2]) == 2
    assert size([1,2,3]) == 3
}
print(width("one"),size([3]))
"""


class FixedQueries(CompilerCase):
    def query(self, sql, *options):
        return json.loads(self.command("query", "--format=json", *options, sql).stdout)

    def test_size_parameters_disambiguate_specializations(self):
        self.source(SIZES)
        for flags in [(), ("--no-update",), ("--no-cache",)]:
            functions = self.query("select name,types from functions where generic order by name", *flags)
            self.assertEqual(functions, [{"name": "size", "types": ["T[N]"]},
                                         {"name": "width", "types": ["str[N]"]}])
            rows = self.query("select function,key,types from instances where function in ('size','width')", *flags)
            expected = {"int[1]", "int[2]", "int[3]", "str[2]", "str[3]", "str[4]"}
            self.assertEqual({r["types"][0] for r in rows}, expected)
            self.assertEqual(len({r["key"] for r in rows}), 6)
            bindings = self.query("select type from bindings where kind = 'parameter'", *flags)
            self.assertEqual({r["type"] for r in bindings}, expected)

    def test_size_specializations_have_separate_witnesses(self):
        self.source(SIZES)
        report = json.loads(self.command("cover", "--format=json").stdout)
        rows = [r for r in report["coverage"] if r["kind"] == "instance" and r["name"] in {"size", "width"}]
        self.assertEqual(len({r["identity"] for r in rows}), 6)
        sql = "select types,hits from coverage where kind='instance' and name in ('size','width')"
        got = {r["types"][0]: r["hits"] for r in self.query(sql)}
        self.assertEqual(got, {"int[1]": 0, "int[2]": 1, "int[3]": 1, "str[2]": 1, "str[3]": 0, "str[4]": 1})

    def test_explicit_preserves_dimension_and_spelling(self):
        self.source(SIZES)
        result = self.command("explicit", "--level=2").stdout
        self.assertIn(b"size(T xs[N])", result)
        self.assertIn(b"width(str[N] item)", result)
        self.assertIn(b"N resolves to 2 in size(int[2])", result)
        self.assertIn(b"N resolves to 4 in width(str[4])", result)
        self.source(result)
        self.command("test")
        self.assertEqual(result, self.command("explicit", "--level=2").stdout)

    def test_field_shapes_and_fixed_local_insertion_points(self):
        self.source("""dataclass Row { int xs[3]; str[5] id }
const count = 2
str[count+3] name = "hi"
int data[3] = [1,2,3]
r = Row(data,name)
print(r.id, r.xs)
""")
        fields = self.query("select name,type from fields order by name")
        self.assertEqual(fields, [{"name": "id", "type": "str[5]"}, {"name": "xs", "type": "int[3]"}])
        refs = self.query("select name,type from refs where name in ('id','xs') order by name")
        self.assertEqual(refs, [fields[0], fields[0], fields[1], fields[1]])
        local = self.query("select name,type from bindings where name in ('data','name') order by name")
        self.assertEqual(local, [{"name": "data", "type": "int[3]"}, {"name": "name", "type": "str[5]"}])
        explicit = self.command("explicit", "--level=2").stdout
        self.assertIn(b"let str[count+3] name", explicit)
        self.assertIn(b"let int data[3]", explicit)
        self.source(explicit)
        self.assertEqual(self.command("run").stdout, b"hi [1, 2, 3]\n")

    def test_sizes_in_compiler_reports(self):
        self.source(SIZES.replace('width("one"),size([3])', 'width("one"),width("yo"),size([3]),size([1,2])'))
        report = self.command("build", "--diff").stdout
        for text in [b"width(str[2])", b"width(str[3])", b"size(int[1])", b"size(int[2])"]:
            self.assertIn(text, report)
        self.command("doc")
        pages = (self.work / "docs").glob("*.html")
        text = html.unescape("".join(page.read_text() for page in pages))
        self.assertIn("width(str[3] item)", text)
        self.assertIn("size(int xs[2])", text)
