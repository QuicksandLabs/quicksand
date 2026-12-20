from support import CompilerCase


class InterfaceDispatch(CompilerCase):
    speakers = """
interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
class Cat { speak() { return "cat" } }
show(dyn Speaker x) { return x.speak() }
"""

    def test_two_word_views_share_caller_without_boxing(self):
        self.output(self.speakers + """
relay(dyn Speaker x) { return show(x) }
pair(dyn Speaker a, dyn Speaker b) { return a.speak(), b.speak() }
dog = Dog("dog")
cat = Cat()
print(relay(dog), relay(cat), pair(cat, dog), pair(dog, cat))
""", "dog cat (cat, dog) (dog, cat)\n")
        listing = self.command("lower").stdout
        self.assertEqual(listing.count(b" show(dyn Speaker x)"), 1)
        self.assertEqual(listing.count(b" relay(dyn Speaker x)"), 1)
        self.assertEqual(listing.count(b" pair(dyn Speaker a, dyn Speaker b)"), 1)
        self.assertIn(b"dyn Speaker.speak -> Dog.speak Cat.speak", listing)

    def test_layout_visible_without_receiver_or_method_call(self):
        self.output(self.speakers + """
inspect(dyn Speaker x) { return sizeof(x), alignof(x) }
dog = Dog("dog")
dyn Speaker pet = dog
print(sizeof(dyn Speaker), alignof(dyn Speaker), inspect(pet))
""", "16 8 (16, 8)\n")
        self.reject(self.speakers + """
dog = Dog("dog")
dyn Speaker pet = dog
int x = pet
print(x.speak())
""", "dynamic borrow cannot escape")

    def test_forward_declaration_and_unrelated_classes(self):
        self.output("""
show(dyn Speaker x) { return x.speak() }
interface Speaker { str speak() }
class Cat { speak() { return "cat" } }
class Ignore { speak() { return 7 } }
print(show(Cat()))
""", "cat\n")
        listing = self.command("lower").stdout
        self.assertIn(b"dyn Speaker.speak -> Cat.speak", listing)
        self.assertNotIn(b"Ignore.speak", listing)

    def test_each_slot_uses_contract_labels_and_defaults(self):
        self.output("""
interface Price { int cost(int units = 7) }
class Item { int cost(int units = 9) { return units } }
bill(dyn Price p) { return p.cost(), p.cost(units=11) }
print(bill(Item()), Item().cost())
""", "(7, 11) 9\n")
        self.reject("""
interface Price { int cost(int units) }
class Item { int cost(int x) { return x } }
bill(dyn Price p) { return p.cost(10) }
print(bill(Item()))
""", "parameter 'units'")

    def test_tuple_results_and_checked_arithmetic(self):
        self.output("""
interface Carrier { (int, str) panic price(int grams) }
class Air { int rate; str name; price(int grams) { return this.rate * grams, this.name } }
class Bike { int fee; price(int grams) { return this.fee, "bike" } }
quote(dyn Carrier carrier, int grams) { return carrier.price(grams) }
print(quote(Bike(25), 40), quote(Air(3, "air"), 40))
""", "(25, bike) (120, air)\n")

    def test_dynamic_calls_require_the_contracts_declared_string_access(self):
        source = """
interface Writer { str visit(mutable(str) s) }
class Reader { str visit(str s) { return s } }
read(dyn Writer w, x) { return w.visit(x) }
"""
        self.output(source + 'mutable(str) s = "cat"; print(read(Reader(), s))', "cat\n")
        self.reject(source + 'print(read(Reader(), "cat"))', "requires a mutable string")
        self.reject(source.replace("mutable(str)", "growable(str)") +
                    'mutable(str) s = "cat"; print(read(Reader(), s))', "requires a growable string")
        self.reject("""
dyn class Printer { str visit(mutable(str) s) { return s } }
class Reader extends Printer { str visit(str s) { return s } }
read(dyn Printer w) { return w.visit("cat") }
print(read(Reader()))
""", "requires a mutable string")

    def test_dynamic_string_access_variance(self):
        source = """
interface Writer { str err panic visit(str s) }
class WriterImpl { BODY }
read(dyn Writer w) { x="cat"; return w.visit(x) }
print(read(WriterImpl()))
"""
        self.output(source.replace("BODY", 'mutable(str) visit(str s) { mutable(str) x=s; return x }'),
                    "cat\n")
        self.reject(source.replace("BODY", "str visit(mutable(str) s) { return s }"), "does not match Writer")
        self.reject(source.replace("BODY", "visit(s) { s[0] = 65; return s }"), "requires stronger access")
        self.reject(source.replace("str err", "mutable(str) err").replace("BODY", "str visit(str s) { return s }"),
                    "weakens the result access")
        self.reject("""
dyn class Printer { mutable(str) visit(str s) { mutable(str) x=s; return x } }
class Writer extends Printer { str visit(str s) { return s } }
""", "weakens the declared result access")

    def test_nominal_constraints_survive_erasure(self):
        for kind in ["explicit", "sealed"]:
            source = f"""
{kind} interface Speaker {{ str speak() }}
class Dog implements Speaker {{ speak() {{ return "dog" }} }}
class Cat {{ speak() {{ return "cat" }} }}
show(dyn Speaker x) {{ return x.speak() }}
"""
            with self.subTest(kind=kind):
                self.output(source + "print(show(Dog()))", "dog\n")
                self.reject(source + "print(show(Cat()))", "must declare implements Speaker")

    def test_call_site_selects_providers_and_reuses_equal_bindings(self):
        self.output("""
interface Roller { int err roll() }
class Dice { roll() { return rand() } }
play(dyn Roller r) { return r.roll() }
one() { return 1 }
two() { return 2 }
dice = Dice()
dyn Roller r = dice
apply(rand=one) { print(play(r)) }
apply(rand=two) { print(play(r)) }
apply(rand=one) { print(play(r)) }
""", "1\n2\n1\n")
        listing = self.command("lower").stdout
        self.assertEqual(listing.count(b" play(dyn Roller r)"), 2)
        self.assertIn(b"play(dyn Roller r) [rand=one", listing)
        self.assertIn(b"play(dyn Roller r) [rand=two", listing)

    def test_shape_outcome_effect_and_visibility_checks(self):
        self.reject("""
interface Reader { int err(OutOfMemory) get(str text) }
class Parser { get(str text) { return int.parse(text) } }
read(dyn Reader r) { return r.get("4") }
print(read(Parser()))
""", "undeclared failure type")
        self.reject("""
interface Reader { pure int err get() }
class Source { get() { return rand() } }
read(dyn Reader r) { return r.get() }
print(read(Source()))
""", "effect 'rand'")
        self.reject(self.speakers + "class Bird {}\nprint(show(Bird()))", "has no 'speak()'")
        self.reject(self.speakers + "bad(dyn Speaker s) { return s._private() }", "private dynamic method")
        self.reject(self.speakers + "bad(dyn Speaker s) { return s.name }", "dynamic borrow cannot escape")
        self.reject(self.speakers + 'tainted Dog d=Dog("rex")\nprint(show(d))', "cannot borrow tainted")

    def test_interface_can_be_declared_in_an_import(self):
        (self.work / "contract.q").write_text("""
interface Speaker { str speak() }
show(dyn Speaker x) { return x.speak() }
""")
        self.output("""
#from "contract.q" import Speaker, show
class Imported implements Speaker { speak() { return "ok" } }
print(show(Imported()))
""", "ok\n")

    def test_unused_view_needs_no_fabricated_receiver(self):
        self.output("""
interface Empty { int id() }
unused(dyn Empty value) { return value.id() }
print("ok")
""", "ok\n")
        self.assertNotIn(b"Empty.id", self.command("lower").stdout)

    def test_late_receiver_discovery_and_table_growth(self):
        source = """
interface Number { int get(); int another() }
read(dyn Number n) { return n.get(), n.another() }
"""
        for n in range(80):
            source += f"class N{n} {{ get() {{ return {n} }}; another() {{ return {n + 1} }} }}\n"
        source += "\n".join(f"print(read(N{n}()))" for n in range(80))
        self.output(source, "".join(f"({n}, {n + 1})\n" for n in range(80)))
        listing = self.command("lower").stdout
        self.assertEqual(listing.count(b" read(dyn Number n)"), 1)
        self.assertIn(b"N79.get", listing)
        self.assertIn(b"N79.another", listing)


class ReceiverIdentity(CompilerCase):
    def test_public_calls_on_this_stay_virtual_and_private_calls_stay_static(self):
        for declarations, contract in [
            ("dyn class Base", "Base"),
            ("interface Named { str label(); (str, str) detail() }\nclass Base", "Named"),
        ]:
            with self.subTest(contract=contract):
                self.output(declarations + """
{
    label() { return "base" }
    _private() { return "static" }
    detail() { return this.label(), this._private() }
}
class Child extends Base {
    label() { return "child" }
    _private() { return "hidden" }
}
""" + f"show(dyn {contract} x) {{ return x.detail() }}\n" +
                    "print(show(Child()), Child().detail())", "(child, static) (base, static)\n")

    def test_ancestor_forwarding_keeps_original_implementation(self):
        self.output("""
dyn class A { str name() { return "A" } }
dyn class B extends A { str name() { return "B" }; int age() { return 3 } }
class C extends B { str name() { return "C" }; int age() { return 5 } }
type Parent = A
show(dyn Parent x) { return x.name() }
forward(dyn B y) { return y.age(), show(y) }
c=C()
dyn B primary=c
dyn A alias=primary
print(forward(c), forward(B()), primary.age(), alias.name())
""", "(5, C) (3, B) 5 C\n")

    def test_no_unchecked_downcast(self):
        self.reject("""
dyn class Base {}
dyn class Child extends Base { int id() { return 1 } }
x = Child()
dyn Base parent = x
dyn Child child = parent
print(child.id())
""", "cannot convert dyn Base to dyn Child")


class ViewLifetimes(CompilerCase):
    program = """
interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
read(dyn Speaker s) { return s.speak() }
dog = Dog("first")
dyn Speaker pet = dog
"""

    def test_borrow_and_copy_hold_owned_fields_until_last_use(self):
        self.source(self.program.replace('"first"', 'str(int.parse(read_line(stdin))) + "!"') + """
other = pet
for i in 0..1000 { _ = str(i) }
print(read(other), pet.speak())
dog.name = "new"
print(dog.name)
""")
        self.assertEqual(self.command("run", stdin=b"747\n").stdout, b"747! 747!\nnew\n")

    def test_no_mutation_relocation_or_alias_move_across_live_view(self):
        for statement in [
            'dog.name = "second"',
            'dog = Dog("second")',
            'alias = dog; alias.name = "second"',
            'if true { dog.name = "new" }',
            'for i in 0..2 { print(pet.speak()); dog.name = "new" }',
        ]:
            with self.subTest(statement=statement):
                self.reject(self.program + "copy_of_view=pet\n" + statement +
                            "\nprint(read(copy_of_view))", "use of moved value")
        self.reject(self.program + "pet = dog", "immutable binding")

    def test_named_storage_and_escape_rules(self):
        self.reject(self.program + 'dyn Speaker temp = Dog("late")', "needs a named receiver")
        self.reject(self.program + "leak(dyn Speaker s) { local=s; return local }",
                    "dynamic borrow cannot escape")
        self.reject(self.program + "capture(dyn Speaker s) { return [s] }", "dynamic borrow cannot escape")

    def test_c03_failure_edges_preserve_existing_borrow(self):
        for fail, arm in [("none", "none"), ('err("no")', "err(_)"), ('err("no")', "_")]:
            with self.subTest(fail=fail, arm=arm):
                self.output(self.program + f"""
maybe(int n) {{ if n == 0 {{ return {fail} }}; return Dog("next") }}
match dog = maybe(0) {{
    ok(_) => print("updated")
    {arm} => print(pet.speak())
}}
""", "first\n")

    def test_c03_panic_and_success_invalidate_a_previous_borrow(self):
        self.reject(self.program + """
broken() { panic("bad") }
match dog = broken() { panic(_) => print(pet.speak()) }
""", "use of moved value")
        self.reject(self.program + """
replace() { return Dog("new") }
match dog = replace() { ok(_) => print(pet.speak()) }
""", "use of moved value")

    def test_linear_owner_cleanup_and_view_use(self):
        source = """
interface Speaker { str speak() }
linear(close) struct Dog { str name; speak() { return this.name } }
close(Dog x) { _ = destruct x }
d = Dog("Rex")
dyn Speaker pet = d
"""
        self.output(source + "name=pet.speak(); close(d); print(name)", "Rex\n")
        self.reject(source + "close(d); print(pet.speak())", "use of moved value")
        self.reject(source + """
read(dyn Speaker alias, Dog x) { name=alias.speak(); close(x); return name }
print(read(pet, d))
""", "use of moved value")


class DynamicCollections(CompilerCase):
    animals = """
interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
class Cat { speak() { return "cat" } }
show(dyn Speaker animal) { return animal.speak() }
dog = Dog("dog")
cat = Cat()
list(dyn Speaker) animals = [dog, cat, dog]
"""

    def test_nominal_carrier_loop_preserves_receiver_and_shared_call(self):
        self.output("""
dyn class Carrier { postage(int grams) { return grams } }
dataclass Bike extends Carrier { int fee; postage(int grams) { return this.fee } }
dataclass Air extends Carrier { int rate; postage(int grams) { return grams * this.rate } }
quote(dyn Carrier carrier, int grams) { return carrier.postage(grams) + 25 }
bike = Bike(100)
air = Air(3)
list(dyn Carrier) options = [bike, air]
for carrier in options { print(quote(carrier, 40)) }
""", "125\n145\n")
        self.assertEqual(self.command("lower").stdout.count(b" quote(dyn Carrier carrier"), 1)

    def test_independent_receivers_and_repeated_aliases(self):
        self.output(self.animals + """
dyn Speaker pet = animals[-2]
other = animals[2]
copy_of_list = animals
list(dyn Speaker) nested = [pet, other, animals[0], pet]
print(animals.len(), copy_of_list[-1].speak())
for x in nested { print(show(x)) }
print([x.speak() for x in animals])
""", "3 dog\ncat\ndog\ndog\ncat\n[dog, cat, dog]\n")

    def test_ancestor_list_upcast_keeps_the_same_original_table(self):
        self.output("""
dyn class A { str speak() { return "base" } }
dyn class B extends A { str speak() { return "middle" } }
class C extends B { str speak() { return "child" } }
read(list(dyn A) xs) { for x in xs { print(x.speak()) } }
b = B()
c = C()
list(dyn B) xs = [b, c]
read(xs)
list(dyn A) ys = xs
print(ys[1].speak())
""", "middle\nchild\nchild\n")
        self.reject("""
dyn class A {}
dyn class B extends A {}
a = A()
list(dyn A) xs = [a]
list(dyn B) ys = xs
""", "cannot convert list(dyn A) to list(dyn B)")

    def test_lists_as_borrowed_parameters_and_temporary_arguments(self):
        self.output(self.animals + """
read(list(dyn Speaker) xs) {
    print(xs.len())
    for item in xs { print(show(item)) }
}
forward(list(dyn Speaker) xs) { read(xs) }
forward(animals)
read([Cat(), Dog("temporary")])
read([])
""", "3\ndog\ncat\ndog\n2\ncat\ntemporary\n0\n")
        self.assertEqual(self.command("lower").stdout.count(b" read(list(dyn Speaker) xs)"), 1)

    def test_inline_forwarding_and_unrolled_traversal_preserve_each_pair(self):
        self.output(self.animals.replace("show(dyn", "inline show(dyn") + """
inline traverse(list(dyn Speaker) xs) {
    unroll(3) for x in xs { print(show(x)) }
}
inline duplicate(dyn Speaker pet) {
    list(dyn Speaker) twice = [pet, pet]
    return twice[0].speak(), show(twice[-1])
}
traverse(animals)
traverse([cat, dog])
traverse([])
print(duplicate(cat), duplicate(dog))
""", "dog\ncat\ndog\ncat\ndog\n(cat, cat) (dog, dog)\n")

    def test_bounded_dynamic_index_and_relative_index(self):
        self.source(self.animals + """
n = int.parse(read_line(stdin))
match animals[n].speak() {
    ok(name) => print(name)
    panic(OutOfBounds code) => print(code)
}
print(show(animals[-3]), animals[-2].speak())
""")
        for index, result in [(-1, "OutOfBounds"), (0, "dog"), (1, "cat"), (3, "OutOfBounds")]:
            with self.subTest(index=index):
                self.assertEqual(self.command("run", stdin=f"{index}\n".encode()).stdout,
                                 f"{result}\ndog cat\n".encode())
        self.fails(self.animals + "print(animals[-4].speak())", "OutOfBounds")
        self.fails(self.animals + "print(animals[3].speak())", "OutOfBounds")

    def test_allocation_is_fallible_and_empty_lists_need_no_storage(self):
        self.output("""
interface Entry { int id() }
class A { id() { return 1 } }
empty() heap(0) { list(dyn Entry) xs = []; return xs.len() }
one() heap(0) { a=A(); list(dyn Entry) xs=[a]; return xs.len() }
print(empty())
match one() { err(OutOfMemory e) => print(e) }
""", "0\nOutOfMemory\n")

    def test_managed_fields_survive_allocation_churn(self):
        self.output("""
interface Name { str get() }
class Named { str value; get() { return this.value } }
run() heap(4096) {
    for i in 0..1500 {
        a = Named("a" + str(i))
        b = Named("b" + str(i))
        list(dyn Name) xs = [a, b, a]
        for k in 0..8 { _ = str(k) }
        assert xs[0].get() == "a" + str(i)
        assert xs[1].get() == "b" + str(i)
        assert xs[-1].get() == "a" + str(i)
    }
}
run()
""", "")

    def test_readonly_and_nonescaping(self):
        for bad, message in [
            ("animals.append(cat)", "read-only access"),
            ("animals[0] = cat", "immutable binding"),
            ("animals = animals", "immutable binding"),
            ("list(dyn Speaker) other = [Cat()]", "needs a named receiver"),
            ("escape(list(dyn Speaker) xs) { return xs }", "dynamic borrow cannot escape"),
            ("escape(list(dyn Speaker) xs) { return xs[0] }", "dynamic borrow cannot escape"),
            ("escape(list(dyn Speaker) xs) { return (xs, 1) }", "dynamic borrow cannot escape"),
            ("erase(copy list(dyn Speaker) xs) {}", "already borrowed"),
            ("erase(list(dyn Speaker) xs) { xs[1] = Cat() }", "immutable binding"),
            ("list(int) ys = animals", "dynamic borrow cannot escape"),
        ]:
            with self.subTest(bad=bad):
                self.reject(self.animals + bad, message)

    def test_copy_and_loop_cannot_hide_a_stale_receiver(self):
        for bad in [
            'dog.name = "new"; print(animals[0].speak())',
            'xs = animals; dog = Dog("new"); print(xs[2].speak())',
            'pet = animals[0]; dog.name = "new"; print(show(pet))',
            'for x in animals { print(x.speak()); dog.name = "other" }',
            'for x in animals { dog.name = "other"; print(x.speak()) }',
            'alias = dog; alias.name = "new"; print(animals[0].speak())',
            'dog.name = "new"; for pet in animals { print(pet.speak()) }',
        ]:
            with self.subTest(bad=bad):
                self.reject(self.animals + bad, "use of moved value")
        self.output(self.animals + 'print(animals[0].speak()); dog.name = "new"; print(dog.name)',
                    "dog\nnew\n")

    def test_linear_move_invalidates_list_and_checked_call_arguments(self):
        source = """
interface Speaker { str speak() }
linear(close, fail=cleanup) struct Dog { str name; speak() { return this.name } }
close(Dog x) { _ = destruct x }
cleanup(Dog x) { _ = destruct x }
d = Dog("Rex")
list(dyn Speaker) pets = [d, d]
"""
        self.output(source + "value = pets[0].speak(); close(d); print(value)", "Rex\n")
        self.reject(source + "close(d); print(pets[1].speak())", "use of moved value")
        self.reject(source + """
read(list(dyn Speaker) xs, Dog other) { print(xs[0].speak()); close(other) }
read(pets, d)
""", "use of moved value")
