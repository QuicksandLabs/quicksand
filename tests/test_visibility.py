import json

from support import CompilerCase


class Visibility(CompilerCase):
    def setUp(self):
        super().setUp()
        self.model = self.work / "model.q"

    def test_private_declarations_and_nested_access(self):
        self.model.write_text("""
private type Key = int
private interface Named { str label() }
private class Secret {
    private Key id
    private str value
    private read() { return this.value }
    label() { return this.read() }
}
private show(Named item) { return item.label() }
private inline get(Secret item) { return item.id }
reveal(n) { s = Secret(n, "x"); return get(s), show(s) }
""")
        self.output('#from "model.q" import reveal\nprint(reveal(12))', "(12, x)\n")
        self.output('#import "model.q" as m\nprint(m.reveal(17))', "(17, x)\n")
        for name in ["Secret", "Key", "Named", "show", "get"]:
            with self.subTest(name=name):
                self.reject(f'#from "model.q" import {name}\nprint(0)', "no public")
                self.reject(f'#import "model.q" as m\nprint(m.{name}())', "private member")

    def test_fields_methods_and_named_arguments(self):
        self.model.write_text("""
class Box {
    private int item
    private read() { return this.item }
    get() { return this.read() }
    int code
}
create() { return Box(code=4, item=7) }
""")
        imports = '#from "model.q" import Box, create\n'
        self.output(imports + "x=create()\nx.code=8\nprint(x.get(),x.code)", "7 8\n")
        for expression, problem in [
            ("print(create().item)", "private field"),
            ("x=create()\nx.item=12\nprint(x.get())", "private field"),
            ("x=create()\nprint(x.read())", "private method"),
            ("print(create())", "private field"),
            ("print(Box(3,4).get())", "private field"),
            ("print(Box(code=3,item=4).get())", "private field"),
            ("show({int item} x) {return 1}\nprint(show(create()))", "has no field"),
            ("show({int read()} x) {return 1}\nprint(show(create()))", "has no 'read()'"),
        ]:
            with self.subTest(expression=expression):
                self.reject(imports + expression, problem)

    def test_private_union_variants_payload_and_patterns(self):
        self.model.write_text("""
private union Internal { Entry(int n) }
union Item { private Hidden(int n); Public(int n); Masked(private int n) }
hide() { return Hidden(6) }
mask() { return Masked(8) }
internal() { return Entry(1) }
""")
        qualified = '#import "model.q" as m\n'
        self.output(qualified + "print(m.Public(4).tag())", "1\n")
        self.output(qualified + "print(match m.mask() { Masked(_) => 7 _ => 0 })", "7\n")
        for name in ["Internal", "Entry", "Hidden"]:
            with self.subTest(name=name):
                self.reject(f'#from "model.q" import {name}\nprint(0)', "no public")
                self.reject(qualified + f"print(m.{name}(1))", "private member")
        for expression, problem in [
            ("print(m.hide())", "private variant"),
            ("print(match m.hide() { Hidden(x) => x _ => 0 })", "private variant"),
            ("print(match m.internal() { Entry(x) => x })", "private variant"),
            ("print(match m.mask() { Masked(x) => x _ => 0 })", "private field"),
            ("print(m.Masked(1).tag())", "private field"),
        ]:
            with self.subTest(expression=expression):
                self.reject(qualified + expression, problem)

    def test_explicit_and_underscore_nonvirtual_methods(self):
        for declaration, name in [("private item", "item"), ("_item", "_item")]:
            with self.subTest(declaration=declaration):
                self.model.write_text(f"""
dyn class Base {{
    {declaration}() {{ return "base" }}
    label() {{ return this.{name}() }}
}}
class Child extends Base {{
    {declaration}() {{ return "child" }}
}}
""")
                imports = '#from "model.q" import Base, Child\n'
                self.output(imports + "get(dyn Base b) { return b.label() }\nprint(get(Child()))", "base\n")
                self.reject(imports + f"print(Child().{name}())", "private method")
                self.reject(imports + f"get(dyn Base b) {{ return b.{name}() }}\nprint(get(Child()))",
                            "private dynamic method")
        self.reject("""
dyn class Base { item() { return "base" } }
class Child extends Base { private item() { return "child" } }
print(Child().item())
""", "cannot become private")

    def test_imported_names_are_not_reexported(self):
        self.model.write_text("""
type Count = int
interface Read { int id }
struct Entry { int id }
union Result { Empty() }
key() { return 7 }
""")
        (self.work / "facade.q").write_text("""
#from "model.q" import Count, Read, Entry, Result, Empty, key
visible() { return key() }
""")
        facade = '#import "facade.q" as api\n'
        self.output(facade + "print(api.visible())", "7\n")
        for name in ["Count", "Read", "Entry", "Result", "Empty", "key"]:
            with self.subTest(name=name):
                self.reject(f'#from "facade.q" import {name}\nprint(0)', "no public")
                self.reject(facade + f"print(api.{name}())", "private member")

    def test_provider_and_override_paths(self):
        self.model.write_text("""
apply _source (rand = () { return 1 })
private fixed() { return 12 }
public() { return rand() }
private print(int value) {}
""")
        imports = '#import "model.q" as m\n'
        self.output(imports + "print(m.public())", "1\n")
        self.reject(imports + "apply (rand=m.fixed) { print(rand()) }", "rand needs")
        self.reject(imports + "apply (io=m) { print(3) }", "io provider requires print")
        self.reject(imports + "apply (m._source.rand = () { return 7 }) { print(m.public()) }",
                    "unknown override scope")

    def test_visibility_invalidates_cached_resolution(self):
        self.source('#import "model.q" as model\nprint(model.answer())')
        for prefix, status in [("", 0), ("private ", 1), ("", 0), ("private ", 1)]:
            with self.subTest(prefix=prefix):
                self.model.write_text(f"{prefix}int answer() {{ return 9 }}")
                cached = self.command("run", status=status)
                fresh = self.command("run", "--no-cache", status=status)
                self.assertEqual(cached.stdout, fresh.stdout)
                self.assertEqual(cached.stderr, fresh.stderr)
                if status:
                    self.assertIn(b"private member", cached.stderr)
                else:
                    self.assertEqual(cached.stdout, b"9\n")

    def test_library_query_and_explicit_rewrite(self):
        self.source("""
private copy(x) { return x }
int _inner(int x) { return copy(x) }
int api(int x) { return _inner(x) }
""")
        self.command("build", "--lib", "shared", "main.q", "-o", "libapi.so")
        header = (self.work / "libapi.h").read_text()
        self.assertIn(" api(", header)
        self.assertNotIn("_inner", header)
        self.assertNotIn("copy", header)
        rows = json.loads(self.command("query", "--format=json",
                                       "select name, exported from functions").stdout)
        self.assertEqual({row["name"]: row["exported"] for row in rows},
                         {"copy": False, "_inner": False, "api": True})
        edited = self.command("explicit", "main.q", "--lib", "shared", "--observed").stdout
        self.assertIn(b"private int copy(int x)", edited)
        self.source(edited)
        self.command("build", "--lib", "shared", "main.q", "-o", "libapi.so")
        self.assertEqual((self.work / "libapi.h").read_text(), header)

    def test_invalid_modifier_locations(self):
        for fragment, message in [
            ("private private answer() {return 3}", "duplicate private"),
            ("private test \"hidden\" {}", "test cannot declare visibility"),
            ("private print(3)", "only declarations"),
            ("private #import <stdio>", "only declarations"),
            ("private", "only declarations"),
        ]:
            with self.subTest(fragment=fragment):
                self.reject(fragment, message)

    def test_generic_modifiers_formatter_and_diffs(self):
        source = """
private generic T
T first(T x) { return x }
generic T
private T second(T x) { return first(x) }
print(second(11), first("ok"))
"""
        self.output(source, "11 ok\n")
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, b"11 ok\n")
        self.command("build")
        self.source(source.replace("private ", ""))
        changes = self.command("build", "--diff").stdout
        self.assertIn(b"visibility", changes)
        self.assertIn(b"private", changes)

    def test_import_cannot_shadow_an_alias_or_interface(self):
        self.model.write_text("int Read() { return 3 }")
        for declaration in ["type Read = int", "private interface Read { int id }"]:
            with self.subTest(declaration=declaration):
                self.reject('#from "model.q" import Read\n' + declaration, "type name conflicts with import")
