from support import CompilerCase

PRICING = """dataclass Mug { int cents }
dataclass Book { int cents }
price(item, units) {
    amount = item.cents * units
    amount += 50
    return amount
}
print(price(Mug(19), 4))
print(price(Book(55), 3))
"""


class ExplicitTests(CompilerCase):
    def annotated(self, source, *args):
        self.source(source)
        original = self.path.read_bytes()
        result = self.command("explicit", *args, "main.q")
        self.assertIn(b"unverified", result.stderr)
        self.assertEqual(self.path.read_bytes(), original)
        self.source(result.stdout)
        self.command("check", "--no-cache")
        second = self.command("explicit", *args)
        self.assertEqual(second.stdout, result.stdout)
        self.assertEqual(self.command("explicit", *args, "--diff").stdout, b"")
        return result.stdout.decode()

    def test_implicit_types_and_comments(self):
        source = 'x = [1, 2]\ny = "yes"\nprint(x, y)\n'
        result = self.annotated(source)
        self.assertEqual(result, 'list(int) x = [1, 2]\ngrowable(str) y = "yes"\nprint(x, y)\n')
        self.assertEqual(self.command("run").stdout, b"[1, 2] yes\n")

    def test_levels_and_names(self):
        self.source(PRICING)
        previous = 0
        for n, name in enumerate(("types", "bindings", "effects", "ownership", "all"), 1):
            with self.subTest(name=name):
                first = self.command("explicit", "--constraints", f"--level={n}").stdout
                second = self.command("explicit", "--constraints", "--level", name).stdout
                self.assertEqual(first, second)
                self.assertIn(b"int amount =", first)
                self.assertGreater(len(first), previous)
                previous = len(first)
                for level in range(n + 1, 6):
                    self.assertNotIn(f"@qs explicit {level} ".encode(), first)

    def test_spec_pricing_constraints(self):
        result = self.annotated(PRICING, "--constraints", "--level", "2")
        self.assertIn("int panic price({ int cents } item, int units)", result)
        self.assertIn("    mut int amount = item.cents * units", result)
        self.assertIn("    amount += 50", result)
        self.assertEqual(self.command("run").stdout, b"126\n215\n")
        self.source(result + "dataclass Pen { int cents }\nprint(price(Pen(3), 6))\n")
        self.assertEqual(self.command("run").stdout, b"126\n215\n68\n")

    def test_spec_pricing_observed(self):
        result = self.annotated(PRICING, "--observed", "--level", "bindings")
        self.assertIn("int panic price((Book | Mug) item, int units)", result)
        self.assertIn("mut int amount", result)
        self.assertEqual(self.command("run").stdout, b"126\n215\n")
        self.source(result + "dataclass Pen { int cents }\nprint(price(Pen(3), 6))\n")
        self.assertIn(b"type list", self.command("check", status=1).stderr)

    def test_existing_annotations_and_generic_declared_result(self):
        source = """generic T
T identity(T x) { return x }
int f(int x) { return identity(x) }
print(f(7))
"""
        result = self.annotated(source, "--observed", "--level", "bindings")
        self.assertIn("T identity(T x)", result)
        self.assertIn("int f(int x)", result)
        self.assertIn("T resolves to int", result)
        self.source(result + 'print(identity("other"))\n')
        self.assertEqual(self.command("run").stdout, b"7\nother\n")

    def test_default_does_not_close_generic_declaration(self):
        source = 'identity(value) { return value }\nprint(identity(3))\n'
        for policy in ((), ("--constraints",)):
            result = self.annotated(source, *policy)
            self.assertIn("identity(value)", result)
            self.assertIn("open parameter value inferred as int", result)
            self.source(result + 'print(identity("still generic"))\n')
            self.assertEqual(self.command("run").stdout, b"3\nstill generic\n")

    def test_uninstantiated_function_stays_open(self):
        source = 'unused(obj) { return obj.thing }\nprint(1)\n'
        result = self.annotated(source, "--constraints")
        self.assertIn("unresolved", result)
        self.assertIn("unused(obj)", result)
        self.source(source)
        self.assertIn(b"no observed calls", self.command("explicit", "--observed", "--write", status=1).stderr)
        self.assertEqual(self.path.read_text(), source)

    def test_unrepresentable_correlations_rejected_before_writing(self):
        source = 'show(x, y) { print(x, y) }\nshow(1, "abc")\nshow(2.5, 3)\n'
        self.source(source)
        for mode in ((), ("--write",), ("--diff",), ("--out", "other")):
            result = self.command("explicit", "--observed", *mode, status=1)
            self.assertIn(b"observed type relationships", result.stderr)
            self.assertEqual(result.stdout, b"")
            self.assertEqual(self.path.read_text(), source)
            self.assertFalse((self.work / "other").exists())

    def test_correlated_observations_share_a_type_variable(self):
        source = 'pair(x, y) { print(x, y) }\npair(1, 2)\npair(1.5, 2.5)\n'
        result = self.annotated(source, "--observed", "--level", "2")
        self.assertIn("generic T = (double | int)", result)
        self.assertIn("pair(T x, T y)", result)
        self.assertEqual(self.command("run").stdout, b"1 2\n1.5 2.5\n")
        self.source(result + "int x = 3\ndouble y = 4.5\npair(x, y)\n")
        self.command("check", status=1)

    def test_existing_formal_does_not_hide_a_correlation(self):
        source = 'generic T\nshow(T x, y) { print(x, y) }\nshow(1, true)\nshow(2.0, 3)\n'
        self.source(source)
        result = self.command("explicit", "--observed", "--write", status=1)
        self.assertIn(b"observed type relationships", result.stderr)
        self.assertEqual(self.path.read_text(), source)

    def test_full_product_keeps_independent_parameters(self):
        source = 'show(x, y) { print(x, y) }\nshow(1, true)\nshow(2.5, false)\nshow(1, 3)\nshow(1.5, 3)\n'
        result = self.annotated(source, "--observed")
        self.assertIn("show((double | int) x, (bool | int) y)", result)
        self.assertNotIn("generic ", result)

    def test_coincidental_pairs_remain_independent_in_constraints(self):
        source = "show(x, y) { print(x, y) }\nshow(1, 2)\nshow(1.5, 2.5)\n"
        result = self.annotated(source, "--constraints")
        self.assertIn("show(x, y)", result)
        self.assertNotIn("generic ", result)

    def test_forwarded_equality_uses_shared_parameter(self):
        source = """generic T
pair(T x, T y) { print(x, y) }
sender(left, right) { pair(left, right) }
sender(2, 3)
sender(1.5, 2.5)
"""
        result = self.annotated(source, "--constraints")
        self.assertIn("generic T1", result)
        self.assertIn("sender(T1 left, T1 right)", result)

    def test_required_methods_and_transitive_interface(self):
        source = """interface Speaker { str speak() }
class Dog { str speak() { return "dog" } }
class Cat { speak() { return "cat" } }
say(x) { return x.speak() }
through(x) { return say(x) }
print(through(Dog()), through(Cat()))
"""
        result = self.annotated(source, "--constraints", "--level", "2")
        self.assertIn("str say(Speaker x)", result)
        self.assertIn("str through(Speaker x)", result)
        self.assertIn("resolved call Dog.speak()", result)
        self.assertEqual(self.command("run").stdout, b"dog cat\n")

    def test_ambiguous_and_nominal_interfaces_not_selected(self):
        source = """interface Priced { int cents }
interface Value { int cents }
explicit interface Named { int cents }
""" + PRICING
        result = self.annotated(source, "--constraints")
        self.assertIn("price({ int cents } item, int units)", result)

    def test_sequence_method_requirement(self):
        source = 'length(x) { return x.len() }\nprint(length("abc"), length([3, 4]))\n'
        result = self.annotated(source, "--constraints")
        self.assertIn("int length({ int len() } x)", result)
        self.assertEqual(self.command("run").stdout, b"3 2\n")

    def test_typed_and_inferred_mutable_declarations_move_together(self):
        source = "int counter = 7\nseq = [1]\nseq.append(8)\ncounter += 2\nname = 5\nprint(seq, counter, name)\n"
        result = self.annotated(source, "--level=bindings")
        self.assertIn("mut int counter = 7", result)
        self.assertIn("mut list(int) seq", result)
        self.assertIn("let int name = 5", result)
        self.assertEqual(self.command("run").stdout, b"[1, 8] 9 5\n")

    def test_repeated_binding_names_in_distinct_scopes(self):
        source = """f(bool condition) {
    if condition {
        x = 1
        x += 1
        print(x)
    } else {
        x = "still"
        print(x)
    }
}
f(false)
"""
        result = self.annotated(source, "--level=2")
        self.assertIn("mut int x = 1", result)
        self.assertIn('let growable(str) x = "still"', result)
        self.assertEqual(self.command("run").stdout, b"still\n")

    def test_preserve_folding_and_show_unspellable_choices(self):
        source = "a = 1\nb = a * 3\nprint(b)\n"
        result = self.annotated(source, "--level=2")
        self.assertIn("int a = 1", result)
        self.assertIn("int b = a * 3", result)
        self.assertTrue("let int a" in result or "let binding a" in result)
        self.assertEqual(self.command("run").stdout, b"3\n")

    def test_conservative_binding_fallback_is_local(self):
        source = "keep(int n) { value = n; print(value) }\na = 1\nb = a * 3\nkeep(b)\n"
        result = self.annotated(source, "--level=2")
        self.assertIn("let int value = n", result)
        self.assertEqual(self.command("run").stdout, b"3\n")

    def test_destructuring_and_loop_variables(self):
        source = "a, b = 1, 2\nfor item in [a,b] { print(item) }\n"
        result = self.annotated(source, "--level=2")
        self.assertIn("a has type int", result)
        self.assertIn("b has type int", result)
        self.assertIn("item has type int", result)
        self.assertEqual(self.command("run").stdout, b"1\n2\n")

    def test_defaults_conversions_and_effects(self):
        source = "combine(int64 x, int n = 1) { return x + n }\nint y = 7\nprint(combine(y))\n"
        result = self.annotated(source, "--level=effects")
        self.assertIn("selected default combine.n", result)
        self.assertIn("resolved call combine(int64, int)", result)
        self.assertIn("conversion int to int64", result)
        self.assertIn("effects(io.write)", result)
        self.assertEqual(self.command("run").stdout, b"8\n")

    def test_panic_and_error_alternatives(self):
        result = self.annotated(PRICING, "--constraints", "--level", "effects")
        self.assertIn("effects(panic) int panic(IntegerOverflow) price", result)
        self.assertIn("propagates IntegerOverflow", result)
        self.assertIn("WriteFailed", result)
        self.assertNotIn("explicit 4", result)

    def test_dynamic_dispatch(self):
        source = """dyn class Base { int pick() { return 1 } }
class Child extends Base { int pick() { return 2 } }
show(dyn Base obj) { print(obj.pick()) }
show(Base())
show(Child())
"""
        result = self.annotated(source, "--level", "ownership")
        self.assertIn("forms dyn Base", result)
        self.assertIn("dyn Base selects slot", result)
        self.assertIn("borrowed view", result)
        self.assertIn("Child.pick()", result)
        self.assertEqual(self.command("run").stdout, b"1\n2\n")

    def test_anonymous_apply_providers_retain_their_distinct_origins(self):
        source = """pick() { return rand() }
apply (rand = () { return 11 }) { print(pick()) }
apply (rand = () { return 22 }) { print(pick()) }
"""
        result = self.annotated(source, "--level=effects")
        contexts = {line for line in result.splitlines() if "pick context rand=" in line}
        self.assertEqual(len(contexts), 2)
        self.assertNotIn("pure int pick()", result)
        self.assertEqual(self.command("run").stdout, b"11\n22\n")

    def test_ownership_and_layout(self):
        result = self.annotated(PRICING, "--constraints", "--level", "all")
        for term in ("frame", "stack bound", "layout record", "copy threshold", "pass item by value",
                     "retained check for IntegerOverflow", "instance price(Book, int)", "x86-64-v3"):
            self.assertIn(term, result)
        self.assertEqual(result.count("price alternatives IntegerOverflow"), 1)

    def test_direct_and_guarded_targets(self):
        source = "bits(int x) target(v3, default) { return popcount(x) }\nprint(bits(42))\n"
        generic = self.annotated(source, "--level", "all")
        self.assertIn("target=v3", generic)
        self.assertIn("target=default", generic)
        specific = self.annotated(source, "--level", "all", "--target=v1", "--cpu=zen5", "--proof-budget", "25")
        self.assertIn("x86-64-v1, CPU zen5, proof budget 25", specific)
        self.assertNotIn("target=v3", specific)

    def test_database_route(self):
        source = """#import <db>
dataclass Item { int value }
shop = db.memory()
shop.put("items", 8, Item(3))
"""
        result = self.annotated(source, "--level", "all")
        self.assertIn("database route", result)
        self.assertIn("write items", result)
        self.assertIn("db.write", result)

    def test_invalid_options_and_unknown_level(self):
        self.source(PRICING)
        invalid = (
            ("--level", "6"), ("--level", "0"), ("--level", "ownerships"), ("--level",),
            ("--level=1", "--level=2"), ("--out",), ("--out=",), ("--write", "--diff"),
            ("--diff", "--out", "other"), ("--observed", "--constraints"), ("--verified",), ("--evidence",),
            ("--observed", "--observed"), ("--write", "--write"), ("--target=v9",),
        )
        for args in invalid:
            with self.subTest(args=args):
                result = self.command("explicit", *args, status=1)
                self.assertEqual(result.stdout, b"")
                self.assertEqual(self.path.read_text(), PRICING)
                self.assertFalse((self.work / "other").exists())

    def test_text_access_inference_survives_forwarding(self):
        source = """write(s) { s[0] = 65; return s }
forward(s) { return write(s) }
grow(s) { s += "!"; return s }
word = "cat"
print(forward(word), grow(word), word)
"""
        for policy in ("--observed", "--constraints"):
            with self.subTest(policy=policy):
                result = self.annotated(source, policy, "--level=2")
                self.assertIn("write(mutable(str) s)", result)
                self.assertIn("forward(mutable(str) s)", result)
                self.assertIn("grow(growable(str) s)", result)
                self.assertIn('growable(str) word = "cat"', result)
                self.assertEqual(self.command("run").stdout, b"Aat cat! cat\n")

    def test_declared_text_access_qualifiers_are_preserved(self):
        source = """edit(mutable(ascii) word) { word[0] = 90; return word }
repeat(growable(str) word) { word += word; return word }
mutable(ascii) a = "ab"
growable(str) b = "cd"
print(edit(a), repeat(b), a, b)
"""
        result = self.annotated(source, "--level=all")
        self.assertIn("edit(mutable(ascii) word)", result)
        self.assertIn("repeat(growable(str) word)", result)
        self.assertIn('mutable(ascii) a = "ab"', result)
        self.assertIn('growable(str) b = "cd"', result)
        self.assertEqual(self.command("run").stdout, b"Zb cdcd ab cd\n")

    def test_growable_text_locals_and_constant_text(self):
        source = """base = "one"
base += " two"
starting = "hello"
starting[0] = 89
const fixed = "end"
NAME = "upper"
print(base, starting, fixed, NAME)
"""
        result = self.annotated(source, "--level=2")
        self.assertIn("mut growable(str) base", result)
        self.assertIn("mut growable(str) starting", result)
        self.assertIn("const str fixed", result)
        self.assertIn("str NAME", result)
        self.assertEqual(self.command("run").stdout, b"one two Yello end upper\n")

    def test_dynamic_collection_aliases_and_element_views(self):
        source = """interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
class Cat { speak() { return "cat" } }
show(dyn Speaker animal) { return animal.speak() }
dog = Dog("dog")
cat = Cat()
list(dyn Speaker) animals = [dog, cat, dog]
dyn Speaker pet = animals[-2]
other = animals[2]
alias = animals
print(show(pet), show(other), show(alias[0]))
"""
        result = self.annotated(source, "--level=all")
        self.assertIn("let dyn Speaker pet", result)
        self.assertIn("let dyn Speaker other", result)
        self.assertIn("let list(dyn Speaker) animals", result)
        self.assertIn("let list(dyn Speaker) alias", result)
        self.assertIn("dyn Speaker selects slot", result)
        self.assertEqual(self.command("run").stdout, b"cat dog dog\n")

    def test_observed_text_and_integer_pairs_preserve_snapshots(self):
        source = 'pair(x, y) { print(x, y) }\npair(1, 2)\npair("a", "b")\n'
        result = self.annotated(source, "--observed", "--level=ownership")
        self.assertIn("generic T = (int | str)", result)
        self.assertIn("pair(T x, T y)", result)
        self.assertEqual(self.command("run").stdout, b"1 2\na b\n")

    def test_wide_literals_and_formatted_text(self):
        source = 'utf16 name = "日🌿"\ncount = 3\nprint(name, f"count {count}")\n'
        result = self.annotated(source, "--level=all")
        self.assertIn("utf16 name", result)
        self.assertIn("日🌿", result)
        self.assertEqual(self.command("run").stdout.decode(), "日🌿 count 3\n")
