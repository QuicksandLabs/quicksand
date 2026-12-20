import json
from support import CompilerCase


GENERIC = """generic T
class Items {
    list(T) values
    int capacity
    Items(int capacity = 0) { values = []; this.capacity = capacity }
}
generic U
dataclass Box { U value }
generic T
T identity(T value) { return value }
x = Items(int8)(12)
y = Items(str)(12)
print(x.capacity, y.capacity, identity(3), Box(4).value)
"""


class GenericQueries(CompilerCase):
    def test_generic_constructor_keys_use_result_type(self):
        self.source(GENERIC)
        for flags in [(), ("--no-update",), ("--no-cache",)]:
            result = self.command("query", "--format=json", *flags,
                                  "select signature,key from instances where function='Items'")
            instances = json.loads(result.stdout)
            self.assertEqual(len({r["key"] for r in instances}), 2)
            self.assertEqual({r["signature"] for r in instances}, {"int -> Items(int8)", "int -> Items(str)"})
        functions = self.command("query", "--format=json", "select name,signature from functions where generic")
        self.assertEqual({r["signature"] for r in json.loads(functions.stdout)}, {"int -> Items(T)", "T -> T"})

    def test_generic_layout_decisions_use_only_closed_instances(self):
        self.source(GENERIC)
        output = self.command("explicit", "--level=all").stdout
        self.assertIn(b"Box field 1 value U\n", output)
        self.assertNotIn(b"Box field 1 value U, offset", output)
        self.assertNotIn(b"Box layout", output)
        self.assertIn(b"Box(int) layout record, 4 bytes", output)
        self.assertIn(b"Box(int) field 1 value int, offset 0", output)
        for kind in (b"int8", b"str"):
            self.assertIn(b"Items(" + kind + b").Items:constructor(int)", output)
        self.source(output)
        self.assertEqual(output, self.command("explicit", "--level=all").stdout)

    def test_diff_reports_generic_constructor_changes_separately(self):
        self.source(GENERIC)
        self.command("build")
        self.source(GENERIC.replace("Items(int8)(12)", "Items(int16)(12)"))
        diff = self.command("build", "--diff").stdout
        self.assertIn(b"Items(int8)", diff)
        self.assertIn(b"Items(int16)", diff)
