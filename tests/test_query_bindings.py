import json

from support import CompilerCase


BRANCHES = """twice(int base) {
    x = base
    if base > 2 {
        y = x + 1
        x += y
    } else {
        y = x - 1
        x += y
    }
    return x
}
print(twice(3))
"""

FIELDS = """class Base {
    int x
    step() { return x + 1 }
}
class Child extends Base { int y }
v = Child(x=2, y=3)
print(v.step())
v.x += 4
print(v.x,v.y)
"""

ITERATION = """xs = [2,4,6]
for value in xs {
    local = value+2
    print(local)
}
for (i=0; i<3; i++) {
    print(xs[i])
}
ys = [v+1 for v in xs if v > 2]
precheck (first = xs.min(), first > 0) {
    print(first)
}
print(ys)
"""


class BindingQueries(CompilerCase):
    def query(self, sql, *args, flags=()):
        result = self.command("query", "--format=json", *flags, sql, *map(str, args))
        return json.loads(result.stdout)

    def rows(self, sql, *args, flags=()):
        return [list(row.values()) for row in self.query(sql, *args, flags=flags)]

    def check_at(self, line, column, expected, path="main.q"):
        sql = "select name from bindings where at_position(scope,$1,$2,$3) order by name"
        self.assertEqual(self.rows(sql, path, line, column), [[s] for s in sorted(expected.split())])

    def test_block_scopes_begin_after_initializer_and_end_at_brace(self):
        self.source(BRANCHES)
        self.check_at(2, 9, "base")
        self.check_at(3, 8, "base x")
        self.check_at(4, 13, "base x")
        self.check_at(5, 9, "base x y")
        self.check_at(6, 5, "base x")
        self.check_at(8, 9, "base x y")
        self.check_at(10, 12, "base x")
        self.check_at(12, 7, "")
        self.check_at(5, 9, "", "missing.q")
        self.assertEqual(self.rows("select distinct name from bindings where subtype_of(type,'int') "
                                   "and at_position(scope,file,5,10) order by 1"), [["base"], ["x"], ["y"]])

    def test_mutating_reference_is_counted_once_per_source_use(self):
        self.source(BRANCHES)
        rows = self.rows("select line,column,kind from refs where name='x' order by line,column")
        self.assertEqual(rows, [[2, 5, "declaration"], [4, 13, "reference"], [5, 9, "reference"],
                                [7, 13, "reference"], [8, 9, "reference"], [10, 12, "reference"]])
        self.assertEqual(self.rows("select source(span), source(declaration), type_of(span) from refs "
                                   "where at_position(span,file,5,9)"), [["x", "x", "int"]])

    def test_local_identity_survives_whitespace_body_and_line_edits(self):
        self.source(BRANCHES)
        sql = "select name,kind,symbol from refs where function='twice' order by line,column"
        original = self.rows(sql)
        symbols = {row[2] for row in original if row[0] == "y"}
        self.assertEqual(len(symbols), 2)
        self.assertEqual([r[2] for r in original if r[0] == "y" and r[1] == "reference"],
                         [r[2] for r in original if r[0] == "y" and r[1] == "declaration"])
        for text in ["\n\n" + BRANCHES, BRANCHES.replace("x = base", "x   =  base + 20")]:
            self.source(text)
            self.assertEqual(self.rows(sql), original)
            self.assertEqual(self.rows(sql, flags=("--no-update",)), original)
            self.assertEqual(self.rows(sql, flags=("--no-cache",)), original)

    def test_iterator_comprehension_and_precheck_scopes(self):
        self.source(ITERATION)
        self.check_at(2, 14, "xs")
        self.check_at(3, 13, "xs value")
        self.check_at(4, 11, "xs value local")
        self.check_at(6, 11, "xs i")
        self.check_at(7, 11, "xs i")
        self.check_at(9, 7, "xs v")
        self.check_at(9, 20, "xs")
        self.check_at(9, 26, "xs v")
        self.check_at(10, 19, "xs ys")
        self.check_at(10, 29, "xs ys first")
        self.check_at(11, 11, "xs ys first")
        self.check_at(13, 7, "xs ys")
        self.assertEqual(self.rows("select source(scope) from bindings where name='v'"), [["v+1"], ["v > 2"]])

    def test_generator_bindings_are_local_to_element_and_filter(self):
        self.source("""pairs = [(1, 2, 3)]
total = sum(x+y+z for x, y, z in pairs if z > x)
print(total)
""")
        self.check_at(2, 13, "pairs x y z")
        self.check_at(2, 34, "pairs")
        self.check_at(2, 43, "pairs x y z")
        self.check_at(3, 7, "pairs total")
        sql = "select name,source(scope) from bindings where name in ('x', 'y', 'z') order by name,2"
        expected = [[name, scope] for name in ("x", "y", "z") for scope in ("x+y+z", "z > x")]
        for flags in ((), ("--no-update",), ("--no-cache",)):
            self.assertEqual(self.rows(sql, flags=flags), expected)

    def test_for_generator_keeps_inner_and_consumer_scopes_separate(self):
        self.source("""upper = 3
for result in (inner*inner for inner in 1..upper if inner > 0) {
    print(result)
}
print(upper)
""")
        self.check_at(2, 18, "inner upper")
        self.check_at(2, 44, "upper")
        self.check_at(2, 56, "inner upper")
        self.check_at(3, 13, "result upper")
        self.check_at(5, 7, "upper")

    def test_shadowed_register_and_restored_outer_binding(self):
        self.source("""ebx int x = 1
release x
if x > 0 {
    r12d int x = x + 2
    print(x)
}
print(x)
""")
        self.check_at(3, 4, "x")
        self.check_at(4, 18, "x")
        self.check_at(5, 11, "x")
        self.check_at(7, 7, "x")
        at = "select symbol from bindings where at_position(scope,file,$1,$2)"
        outer = self.rows(at, 3, 4)
        self.assertEqual(outer, self.rows(at, 4, 18))
        self.assertNotEqual(outer, self.rows(at, 5, 11))
        self.assertEqual(outer, self.rows(at, 7, 7))

    def test_top_level_bindings_skip_interleaved_functions_and_types(self):
        self.source("""x = 10
f(int b) { return b+1 }
struct Pair { int x; int y }
print(x, f(2), Pair(3,4))
""")
        self.check_at(2, 19, "b")
        self.check_at(3, 19, "")
        self.check_at(4, 7, "x")

    def test_results_and_destructuring_use_source_declarations(self):
        self.source("""(int lo, int hi) bounds(int n) {
    lo = 0
    hi = n
    return
}
first, last = bounds(5)
print(first,last)
""")
        self.assertEqual(self.rows("select name,kind from bindings order by line,column"),
                         [["lo", "result"], ["hi", "result"], ["n", "parameter"],
                          ["first", "local"], ["last", "local"]])
        self.check_at(4, 5, "lo hi n")
        self.check_at(6, 18, "")
        self.check_at(7, 7, "first last")

    def test_position_uses_unicode_scalars_and_half_open_bounds(self):
        self.source('value = 42\r\nprint("😀λ", value)\r\n')
        sql = "select name,type from refs where at_position(span,'main.q',2,$1)"
        for column in range(1, 22):
            self.assertEqual(self.rows(sql, column), [["value", "int"]] if 13 <= column < 18 else [])
        self.assertEqual(self.rows("select count(*) from refs where at_position(span,file,line,column)"), [[2]])
        self.assertEqual(self.rows("select at_position(span,file,1,9223372036854775807) from files"), [[False]])
        self.assertEqual(self.rows("select at_position('main.q@4-0','main.q',1,1)"), [[None]])
        self.assertEqual(self.rows("select at_position('main.q@0-9999','main.q',1,1)"), [[None]])
        self.assertEqual(self.rows("select at_position('main.q@20-25','main.q',2,13)"), [[None]])
        result = self.command("query", "select at_position(span,file,0,1) from files", status=1)
        self.assertIn(b"positive line and column", result.stderr)

    def test_fields_use_declaring_class_across_inheritance(self):
        self.source(FIELDS)
        self.assertEqual(self.rows("select name,owner,type,byte_offset from fields order by line"),
                         [["x", "Base", "int", 0], ["y", "Child", "int", 4]])
        self.assertEqual(self.rows("select type_of(span,'any-instance') from fields order by line"),
                         [["int"], ["int"]])
        sql = ("select r.name, f.owner, r.line, r.column, source(r.declaration) from refs r "
               "join fields f on f.symbol=r.symbol where r.kind='field' order by r.line,r.column")
        expected = [["x", "Base", 3, 21, "x"], ["x", "Base", 6, 11, "x"], ["y", "Child", 6, 16, "y"],
                    ["x", "Base", 8, 3, "x"], ["x", "Base", 9, 9, "x"], ["y", "Child", 9, 13, "y"]]
        self.assertEqual(self.rows(sql), expected)
        self.assertEqual(self.rows(sql, flags=("--no-update",)), expected)
        self.assertEqual(self.rows(sql, flags=("--no-cache", "-j1")), expected)
        self.assertEqual(self.rows("select name,line from refs where kind='type' order by line"),
                         [["Base", 5], ["Child", 6]])

    def test_same_named_fields_and_locals_keep_distinct_symbols(self):
        self.source("""struct Left { int id }
struct Right { private str id }
id = 7
left = Left(id)
right = Right("abc")
print(id,left.id,right.id)
""")
        self.assertEqual(self.rows("select owner,private from fields where name='id' order by owner"),
                         [["Left", False], ["Right", True]])
        self.assertEqual(self.rows("select count(distinct symbol) from refs where name='id'"), [[3]])
        self.assertEqual(self.rows("select type,source(declaration) from refs where kind='field' order by column"),
                         [["int", "id"], ["str", "id"]])

    def test_structural_uses_resolve_per_specialization(self):
        self.source("""struct Left { int id }
struct Right { str id }
read_id(value) { return value.id }
print(read_id(Left(1)), read_id(Right("a")))
""")
        sql = ("select f.owner,r.type,source(r.span),type_of(r.span,r.instance) "
               "from refs r join fields f on f.symbol=r.symbol where r.kind='field' order by f.owner")
        self.assertEqual(self.rows(sql), [["Left", "int", "id", "int"], ["Right", "str", "id", "str"]])
        self.assertEqual(self.rows("select type from bindings where name='value' order by type"), [["Left"], ["Right"]])

    def test_union_variants_payload_fields_and_pattern_locals(self):
        self.source("""union Shape { Circle(int radius); Square(int width) }
area(Shape s) {
    return match s {
        Circle(r) => r*r,
        Square(w) => w*w
    }
}
print(area(Circle(radius=3)))
""")
        self.assertEqual(self.rows("select name,owner from fields order by column"),
                         [["Circle", "Shape"], ["radius", "Shape.Circle"], ["Square", "Shape"], ["width", "Shape.Square"]])
        self.assertEqual(self.rows("select name,line from refs where kind='variant' order by line"),
                         [["Circle", 4], ["Square", 5], ["Circle", 8]])
        self.assertEqual(self.rows("select name,line from refs where kind='field'"), [["radius", 8]])
        self.check_at(4, 22, "s r")
        self.check_at(5, 22, "s w")
        self.assertEqual(self.rows("select kind,name,line from refs where kind='type'"), [["type", "Shape", 2]])

    def test_imports_resolve_nominal_uses_and_explicit_calls(self):
        library = self.work / "model.q"
        library.write_text("struct Item { int id }\nread(Item arg) { return arg.id }\n")
        self.source('#from "model.q" import Item,read\nentry(Item value) { return read(value) }\nprint(entry(Item(7)))\n')
        imports = self.rows("select name,source(declaration),symbol from refs where kind='import' order by column")
        self.assertEqual(imports, [["Item", "Item", "model.q::Item"], ["read", "read", "model.q::read"]])
        sql = ("select file,line,name from refs where symbol='model.q::Item' "
               "and kind='type' order by file,line")
        self.assertEqual(self.rows(sql), [["main.q", 2, "Item"], ["main.q", 3, "Item"], ["model.q", 2, "Item"]])
        for table in ["refs", "fields", "bindings"]:
            sql = f"select * from {table}"
            first = self.rows(sql)
            self.assertTrue(first)
            self.assertEqual(first, self.rows(sql, flags=("--no-update",)))
            self.assertEqual(first, self.rows(sql, flags=("--no-cache",)))
