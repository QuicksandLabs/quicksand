from support import CompilerCase


class GenericFunctions(CompilerCase):
    def test_generic_identity_has_one_body_per_argument_type(self):
        self.output("""
generic T
T id(T x) { return x }
print(id("word"), id(7), id(8), id(true))
""", "word 7 8 true\n")
        listing = self.command("lower").stdout
        self.assertEqual(listing.count(b" id("), 3)
        for name in ("str", "int", "bool"):
            self.assertIn(f"{name} id({name} x)".encode(), listing)

    def test_shared_type_and_independent_type_parameters(self):
        self.output("""
generic item
longer(item a, item b) { return a if a.len() > b.len() else b }
generic T, U
pair(T a, U b) { return a, b }
print(longer("a", "bbb"), longer([1, 2], [3, 4, 5]), pair(1, "ok"))
""", "bbb [3, 4, 5] (1, ok)\n")

    def test_generic_locals_casts_size_and_alignment(self):
        self.output("""
generic Element
inspect(Element x) { Element n = (Element) 1; return x, n, sizeof(Element), alignof(Element) }
uint64 x = 9
int8 y = -8
print(inspect(x), inspect(y))
""", "(9, 1, 8, 8) (-8, 1, 1, 1)\n")

    def test_generic_collection_element_and_result_outcomes(self):
        self.output("""
generic T
T? top(list(T) xs) { return xs.min() }
generic T
list(T) err singleton(T value) {
    list(T) xs = []
    xs.append(value)
    return xs
}
list(uint64) xs = [5, 9]
list(str) empty = []
print(top(xs), top(empty) ?? "empty", singleton("word"), singleton(4))
""", "5 empty [word] [4]\n")

    def test_literals_follow_nonliteral_peers_in_either_order(self):
        self.output("""
generic T
T first(T n, T m = 0) { return n }
generic T
T last(T n, T m = n) { return m }
uint64 x = 7
wrap int8 y = -1
print(first(18446744073709551615, x), first(x), first(m=5, n=x), last(x))
print(first(-128, y), last(y, 127), first(1, 2.0), last(1, 2147483648))
""", "18446744073709551615 7 7 7\n-128 127 1.0 2147483648\n")
        self.reject("""
generic T
choose(T a, T b) { return b }
uint64 n = 0
print(choose(-1, n))
""", "literal does not fit uint64")

    def test_empty_and_populated_list_hints(self):
        self.output("""
generic T
first(list(T) xs, T fallback) { return xs.min() ?? fallback }
uint64 n = 5
print(first([1], n), first([], n), first(fallback=n, xs=[7]), first([1], (uint64)4))
""", "1 5 7 1\n")
        self.reject("""
generic T
first(list(T) xs) { return xs.min() }
print(first([]))
""", "empty list needs an element type")

    def test_real_literal_peer_requires_exact_integer_representation(self):
        source = """
generic T
T keep(T a, T b) { return b }
"""
        self.output(source + "print(keep(9007199254740992, 1.5))", "1.5\n")
        for args in ["9007199254740993, 1.5", "1.5, 9007199254740993"]:
            with self.subTest(args=args):
                self.reject(source + f"print(keep({args}))", "literal cannot be represented exactly")

    def test_named_arguments_evaluate_once_in_source_order(self):
        self.output("""
mark(int n) { print(n); return n }
generic T
triple(T a, T b, T c) { return a, b, c }
print(triple(c=mark(3), b=0, a=mark(1)))
""", "3\n1\n(1, 0, 3)\n")

    def test_generic_constructor_and_method(self):
        self.output("""
class Pet { int age }
type Dog = Pet
generic T
T build(T hint) { return T(7) }
class Pair {
    generic T
    T first(T a, T b) { return a }
}
print(build(Dog(5)).age, Pair().first(9, 4), Pair().first("x", "y"))
""", "7 9 x\n")

    def test_parameter_names_qualifiers_and_identity_match(self):
        generic = """
generic T
first(T a, T b) { return a }
"""
        for declarations in [
            "int a=1; uint64 b=1",
            "wrap int a=1; int b=1",
            "tainted int a=1; int b=1",
            "list(int) a=[1]; list(int64) b=[1]",
            "class A {}\nclass B extends A {}\na=A(); b=B()",
        ]:
            with self.subTest(declarations=declarations):
                self.reject(generic + declarations + "\nprint(first(a,b))", "requires the same type")
        self.reject(generic + "print(first(1, a=2))", "supplied twice")
        self.reject(generic + "print(first(1))", "missing argument")
        self.reject(generic + "print(first(1, other=3))", "unknown argument")

    def test_return_type_and_declared_outcomes_apply_per_instance(self):
        self.reject('generic T\nT wrong(T n) { return "invalid" }\nprint(wrong(3))',
                    "cannot convert str to int")
        self.reject("""
generic T
T inc(T x) { return x + 1 }
print(inc(2147483647))
""", "undeclared outcome")
        self.reject("""
generic T
T identity(T x) { return x }
tainted int x=1
int y=identity(x)
""", "tainted input")

    def test_generic_linear_values_and_dynamic_borrows(self):
        source = """
linear(close) struct Handle { int id }
close(Handle h) { _ = destruct h }
generic T
T identity(T x) { return x }
"""
        self.output(source + "x=identity(Handle(8)); id=x.id; close(x); print(id)", "8\n")
        self.reject(source + "x=Handle(8); close(identity(x)); print(x.id)", "use of moved value")
        self.reject(source + "generic T\ncopying(copy T x) { close(x) }\ncopying(Handle(8))",
                    "cannot copy a linear value")
        self.reject(source + """
dyn class A { int id }
escape(dyn A x) { return identity(x) }
print(escape(A(5)))
""", "dynamic borrow cannot escape")

    def test_generic_constructor_cannot_forge_capability(self):
        self.reject("""
#import <db>
generic T
T forge(T sample) { return T() }
shop = db.memory()
_ = forge(shop)
""", "cannot construct an opaque")

    def test_mock_preserves_generic_contract(self):
        self.source("""
generic T
T identity(T x) { return x }
test "types" {
    mock identity(x) { return x }
    assert identity(true)
    assert identity(7) == 7
}
""")
        self.assertIn(b"PASS types", self.command("test").stdout)
        self.reject("""
generic T = (int | str)
take(T x) { return x }
test "types" { mock take(x) { return x }; assert take(true) }
""", "not accepted by type list")

    def test_invalid_parameters_and_aliases(self):
        for source, diagnostic in [
            ("generic T, T\nf(T x) { return x }", "duplicate generic parameter"),
            ("generic T\nT f() { return 1 }", "must occur in the argument types"),
            ("generic int\nf(int x) { return x }", "shadows a primitive type"),
            ("generic T f(T x) {}", "line above"),
            ("type A=B\ntype B=A", "cyclic type alias"),
            ("type A=void", "expected a concrete value type"),
            ("type A=int|int32", "duplicate type"),
            ("type A=int\ntype A=str", "duplicate type"),
            ("type A=int\nclass A {}", "duplicate type"),
        ]:
            with self.subTest(source=source):
                self.reject(source + "\nprint(0)", diagnostic)


class TypeLists(CompilerCase):
    def test_named_and_inline_are_exact(self):
        source = """
class Dog { str speak() { return "dog" } }
class Cat { str speak() { return "cat" } }
type Pet = Dog | Cat
pet(Pet a) { return a.speak() }
other((Cat | Dog) a) { return a.speak() }
generic T = Pet
both(T a, T b) { return a.speak() + b.speak() }
"""
        self.output(source + "print(pet(Dog()), other(Cat()), both(Dog(), Dog()))", "dog cat dogdog\n")
        self.reject(source + "class Pup extends Dog {}\nprint(pet(Pup()))", "not accepted by type list Pet")
        self.reject(source + "print(other(true))", "not accepted by type list (Cat | Dog)")
        self.reject(source + "print(both(Cat(), Dog()))", "requires the same type")

    def test_bound_is_checked_after_forward_resolution(self):
        source = """
generic T = Pet
T pick(T x) { return x }
type Pet = (int | str)
"""
        self.output(source + 'print(pick(1), pick("ok"))', "1 ok\n")
        self.reject(source + "print(pick(true))", "bool is not accepted by type list Pet")

    def test_alias_and_static_parse(self):
        self.output("""
type Id = Value
type Value = uint64
type Text = str
generic T
T err decode(T hint, str input) { return T.parse(input) }
generic T = Id
T echo(T id) { return id }
Id n = Id.parse("18446744073709551615")
print(echo(18446744073709551615), decode(n, "17"), Text(7))
""", "18446744073709551615 17 7\n")

    def test_type_lists_may_be_larger_than_the_instance_limit(self):
        names = [f"Kind{n}" for n in range(97)]
        source = "\n".join(f"class {name} {{}}" for name in names)
        source += "\ntype Kind = " + " | ".join(names)
        source += "\nshow(Kind n) { return n }\nprint(show(Kind96()))"
        self.output(source, "Kind96()\n")
        self.assertEqual(self.command("lower").stdout.count(b" show("), 1)


class Interfaces(CompilerCase):
    def test_shape_holds_across_cpu_profiles(self):
        self.output("""
interface Count { pure int bits(int n) }
class Counter implements Count {
    int bits(int n) target(v3, default) { return popcount(n) }
}
generic T = Count
count(T obj, int n) { return obj.bits(n) }
print(count(Counter(), 7))
""", "3\n")

    def test_named_inline_and_generic_structural_constraints(self):
        self.output("""
interface Speaker { str speak() }
class Animal { int id; str speak() { return "animal" } }
class Dog extends Animal {}
class Cat implements Speaker { speak() { return "cat" } }
show({ int id; str speak() } x) { return x.id, x.speak() }
say(Speaker x) { return x.speak() }
generic T = Speaker
join(T a, T b) { return a.speak() + b.speak() }
print(show(Dog(5)), say(Cat()), join(Cat(), Cat()))
""", "(5, animal) cat catcat\n")

    def test_builtin_sequence_method_satisfies_shape(self):
        self.output("""
len_of({ int len() } v) { return v.len() }
print(len_of("abcd"), len_of([1,2]), len_of((1,2,3)))
""", "4 2 3\n")

    def test_explicit_and_sealed_require_a_declaration(self):
        source = """
explicit interface Account { bool withdraw(int n) }
sealed interface Tagged { int id }
class Savings implements Account, Tagged {
    int id
    bool withdraw(int n) { return n > 0 }
}
class Inventory { int id; bool withdraw(int n) { return true } }
pay(Account x) { return x.withdraw(8) }
identify(Tagged t) { return t.id }
"""
        self.output(source + "print(pay(Savings(3)), identify(Savings(9)))", "true 9\n")
        self.reject(source + "print(pay(Inventory(3)))", "must declare implements Account")
        self.reject(source + "print(identify(Inventory(3)))", "must declare implements Tagged")

    def test_contract_fails_at_implements_even_if_unused(self):
        for member, implementation, diagnostic in [
            ("int value", "", "has no field 'value'"),
            ("int value", "str value", "does not match int"),
            ("str speak()", "", "has no 'speak()'"),
            ("str speak()", "speak() { return 1 }", "returns int"),
            ("int find(int id)", "find() { return 1 }", "wrong parameter count"),
            ("int find(int id)", "find(int x) { return x }", "parameter 'id'"),
            ("int find(int id)", "find(int64 id) { return 1 }", "parameter 'id'"),
            ("int find(int id)", "find(int id) requires id > 0 { return id }", "adds a precondition"),
            ("str speak(bool ok)", 'speak(bool ok) { if ok { return "a" }; return err("missing") }',
             "failure alternatives"),
            ("pure str err speak()", 'speak() { print(1); return "hi" }', "effect 'io.write'"),
            ("int err(OutOfMemory) number(str x)", "number(str x) { return int.parse(x) }",
             "failure alternatives"),
        ]:
            with self.subTest(implementation=implementation):
                self.reject(f"""
interface Contract {{ {member} }}
class Item implements Contract {{ {implementation} }}
print(0)
""", diagnostic)

    def test_undeclared_shape_checked_even_when_body_ignores_it(self):
        self.reject("""
interface Speaker { str speak() }
class Cat {}
f(Speaker x) { return 9 }
print(f(Cat()))
""", "Cat has no 'speak()' required by Speaker")

    def test_typed_failure_matches_and_is_propagated(self):
        self.output("""
interface Parse { int err(InvalidInteger) number(str x) }
class C implements Parse { number(str x) { return int.parse(x) } }
read(Parse x) { return x.number("3") }
print(read(C()))
""", "3\n")

    def test_imported_rules_and_private_members(self):
        (self.work / "types.q").write_text("""
interface Item { int id }
sealed interface Closed { int id }
type Allowed = int | str
class Hidden { _speak() { return "word" } }
""")
        self.output("""
#from "types.q" import Item, Allowed
dataclass Row implements Item { int id }
show(Item x, Allowed name) { return x.id, name }
print(show(Row(8), "row"))
""", "(8, row)\n")
        self.reject("""
#from "types.q" import Closed
class External implements Closed { int id }
print(0)
""", "only be implemented in its declaring file")
        self.reject("""
#from "types.q" import Hidden
show({ str _speak() } x) { return 1 }
print(show(Hidden()))
""", "has no '_speak()'")


class IncrementalTypes(CompilerCase):
    def test_reused_generic_body_rebinds_types_per_call(self):
        source = """
generic T
T cast(T x) { T n = x; return (T)n }
main() { print(cast(7)) }
"""
        self.output(source, "7\n")
        self.source(source.replace("7)", "8)"))
        warm = self.command("run", "--timings")
        self.assertEqual(warm.stdout, b"8\n")
        self.assertRegex(warm.stderr, rb"reused syntax 1\s+checked 1\s+encoded 1")
        self.source(source.replace("7)", '"text")'))
        rebound = self.command("run", "--timings")
        self.assertEqual(rebound.stdout, b"text\n")
        self.assertRegex(rebound.stderr, rb"reused syntax 1\s+checked 0")

    def test_cached_alias_replays_imports_and_invalidates_on_type_change(self):
        types = self.work / "types.q"
        types.write_text("type Id = uint64")
        source = """
#from "types.q" import Id
read() { Id n = 7; return n }
main() { print(read(), 0) }
"""
        self.source(source)
        self.assertEqual(self.command("run", "-Werror").stdout, b"7 0\n")
        self.source(source.replace("0)", "1)"))
        types.write_text("type  Id=uint64")
        warm = self.command("run", "-Werror", "--timings")
        self.assertEqual(warm.stdout, b"7 1\n")
        self.assertIn(b"reused syntax 1", warm.stderr)
        types.write_text("type Id = double")
        self.assertEqual(self.command("run", "-Werror").stdout, b"7.0 1\n")
        types.write_text("type Id = bool")
        failure = self.command("run", "-Werror", status=1)
        self.assertIn(b"cannot convert int to bool", failure.stderr)
        self.assertEqual(failure.stderr, self.command("run", "-Werror", "--no-cache", status=1).stderr)

    def test_bounds_and_imported_rules_invalidate_cached_calls(self):
        types = self.work / "types.q"
        source = """
#from "types.q" import Allowed
generic T = Allowed
pick(T x) { return x }
main() { print(pick(7)) }
"""
        types.write_text("type Allowed = int | str")
        self.output(source, "7\n")
        types.write_text("type Allowed = bool | str")
        error = self.command("run", status=1)
        self.assertIn(b"not accepted by type list Allowed", error.stderr)
        self.assertEqual(error.stderr, self.command("run", "--no-cache", status=1).stderr)
        source = source.replace('#from "types.q" import Allowed', '').replace("Allowed", "(int | str)")
        self.output(source, "7\n")
        self.source(source.replace("int | str", "bool | str"))
        error = self.command("run", status=1)
        self.assertIn(b"not accepted by type list", error.stderr)
        self.assertEqual(error.stderr, self.command("run", "--no-cache", status=1).stderr)

    def test_interface_shape_invalidates_cached_obligations(self):
        source = """
interface Sized { int len() }
size(Sized value) { return value.len() }
main() { print(size("word")) }
"""
        self.output(source, "4\n")
        self.source(source.replace("int len()", "int count()"))
        error = self.command("run", status=1)
        self.assertIn(b"has no 'count()'", error.stderr)
        self.assertEqual(error.stderr, self.command("run", "--no-cache", status=1).stderr)
