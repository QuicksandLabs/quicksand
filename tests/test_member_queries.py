import json

from support import CompilerCase


MEMBERS = """struct V {
    int n
    operator +(int k) { return V(n + k) }
    operator +(V k) { return V(n + k.n) }
    get value() { return n }
    set value(int x) { n = x }
}
v = V(1)
v.value += 2
print(v + 2, v + v, v.add(3), v.value)
"""


class MemberQueries(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(MEMBERS)

    def query(self, text, *args):
        return json.loads(self.command("query", "--format", "json", *args, text).stdout)

    def test_overloads_have_independent_symbols(self):
        sql = "select symbol, line from functions where receiver = 'V' order by line"
        symbols = ["main.q::V." + name for name in [
            "add:operator:1", "add:operator:2", "get_value:getter", "set_value:setter",
        ]]
        rows = [{"symbol": value, "line": i + 3} for i, value in enumerate(symbols)]
        self.assertEqual(self.query(sql), rows)
        self.assertEqual(self.query(sql, "--no-update"), rows)
        self.assertEqual(self.query(sql, "--no-cache"), rows)
        calls = self.query("select callee_symbol from calls where caller = 'main'")
        self.assertCountEqual([row["callee_symbol"] for row in calls], symbols + [symbols[0], symbols[2]])

    def test_diff_attributes_instances_to_correct_member(self):
        self.command("build")
        self.source(MEMBERS.replace("V(n + k.n)", "n + k.n"))
        result = self.command("build", "--diff").stdout
        self.assertIn(b"V.add:operator:2", result)
        self.assertNotIn(b"V.add:operator:1", result)

    def test_explicit_keeps_operator_and_property_syntax(self):
        before = self.command("run").stdout
        view = self.command("explicit", "--level", "all").stdout
        self.assertIn(b"operator +(int k)", view)
        self.assertIn(b"operator +(V k)", view)
        self.assertIn(b"get value()", view)
        self.assertIn(b"set value(int x)", view)
        self.assertIn(b"V.add:operator:1(int)", view)
        self.assertIn(b"V.add:operator:2(V)", view)
        self.source(view)
        self.assertEqual(self.command("run").stdout, before)
        self.assertEqual(self.command("explicit", "--level", "all").stdout, view)

    def test_explicit_constructor_parameters_include_first_argument(self):
        self.source("""
class Entry {
    int id
    str title
    Entry(number, label) { id = number; title = label }
}
print(Entry(42, "answer"))
""")
        view = self.command("explicit", "--level", "all").stdout
        self.assertIn(b"Entry.Entry:constructor(int, str)", view)
        self.assertIn(b"open parameter number inferred as int", view)
        self.assertIn(b"open parameter label inferred as str", view)
        self.source(view)
        self.assertEqual(self.command("run").stdout, b"Entry(id=42, title=answer)\n")
