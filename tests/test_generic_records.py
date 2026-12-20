from support import CompilerCase


BOX = """
generic T
dataclass Box { T value }
"""

PAIR = """
generic A, B
struct Pair { A first; B second }
"""

DUO = """
generic T
struct Duo { T first; T second }
"""


class GenericRecords(CompilerCase):
    def test_explicit_contextual_and_inferred(self):
        self.output(BOX + """
x = Box(int8)(123)
Box(uint64) y = Box(18446744073709551615)
z = Box("hello")
print(x.value, y.value, z.value, sizeof(Box(int8)), sizeof(Box(uint64)))
""", "123 18446744073709551615 hello 1 8\n")

    def test_generic_function_signature(self):
        self.output(BOX + """
generic T
Box(T) wrap(T item) { return Box(T)(item) }
generic T
T get(Box(T) box) { return box.value }
print(get(wrap(42)), get(wrap("abc")), get(wrap(wrap(7))).value)
""", "42 abc 7\n")

    def test_nested_application(self):
        self.output(BOX + PAIR + """
generic T, U
Pair(U, T) swap(Pair(T, U) p) { return Pair(p.second, p.first) }
x = Pair(Box(2), Box("ok"))
z = swap(x)
print(z.first.value, z.second.value)
""", "ok 2\n")

    def test_repeated_parameter_is_exact(self):
        self.output(DUO + """
int8 x = 90
print(Duo(8, x).first, Duo(second=x, first=1).second, Duo(1, 2.5).second)
""", "8 90 2.5\n")
        self.reject(DUO + "int8 x=2\nint16 y=4\nprint(Duo(x, y))", "requires the same type")
        self.reject(DUO + "int8 x=2\nprint(Duo(128, x))", "does not fit int8")

    def test_bound(self):
        source = BOX.replace("generic T", "generic T = (int | str)")
        self.output(source + 'print(Box(4).value, Box(str)("z").value)', "4 z\n")
        self.reject(source + "print(Box(3.5))", "not accepted by type list")
        self.reject(source + "print(sizeof(Box(bool)))", "not accepted by type list")

    def test_forward_declaration(self):
        self.output("struct Scheduler { list(Box(int)) queues }\n" + BOX + """
q = Scheduler([Box(42)])
print(q.queues[0].value)
""", "42\n")

    def test_method_receiver(self):
        self.output("""
generic T
class Box {
    T value
    T item() { return value }
    Box(T) duplicate() { return Box(value) }
}
print(Box(2).item(), Box("z").duplicate().item())
""", "2 z\n")

    def test_fixed_field(self):
        source = "generic T\nstruct Cells { T points[3] }\n"
        self.output(source + "x=Cells([1,2,3])\nprint(x.points[1], sizeof(Cells(int8)))", "2 3\n")
        self.reject(source + "print(sizeof(Cells(str)))", "requires a scalar element")

    def test_wrong_arity_and_missing_constructor_arguments(self):
        self.reject(BOX + "x=Box(int,str)(1)", "expects 1 type arguments")
        self.reject(BOX + "x=Box()", "missing field")
        self.reject(BOX + "x=Box(value=1,value=1)", "duplicate field")
        self.reject(BOX + "x=Box(1,2)", "too many fields")

    def test_recursive_type(self):
        self.reject("generic T\nstruct Loop { Loop(T) next }\nprint(sizeof(Loop(int)))", "recursive record")
        self.reject("generic T\nstruct Loop { Loop(list(T)) next }\nprint(sizeof(Loop(int)))", "list nesting")

    def test_array_and_list(self):
        self.output(BOX + """
soa Box(int) xs[2] = [Box(1), Box(2)]
ys = []
ys.append(Box(3))
print(xs[1].value, ys[0].value)
""", "2 3\n")

    def test_method_types_and_layout_are_specialized(self):
        self.output(BOX + """
generic T
T unwrap(Box(T) x) { return x.value }
print(unwrap(Box(int8)(7)), unwrap(Box(uint64)(8)), unwrap(Box(int8)(9)))
""", "7 8 9\n")
        report = self.command("layout").stdout
        self.assertEqual(report.count(b"dataclass Box(int8)   1 byte"), 1)
        self.assertEqual(report.count(b"dataclass Box(uint64)   8 bytes"), 1)
        self.assertNotIn(b"dataclass Box   ", report)
        result = self.command("query", "--format=json", "select name,types from functions where generic").stdout
        self.assertIn(b'"types":["Box(T)"]', result)
        result = self.command("query", "--format=json", "select name,type from fields").stdout
        self.assertIn(b'"name":"value","type":"T"', result)

    def test_wrong_nested_type_arguments(self):
        source = BOX + PAIR + """
generic T
T get(Pair(Box(T), Box(T)) p) { return p.first.value }
"""
        self.output(source + "print(get(Pair(Box(3),Box(4))))", "3\n")
        self.reject(source + 'print(get(Pair(Box(3),Box("x"))))', "requires the same type")
        self.reject(source + "print(get(Pair(3,4)))", "expected Box(T)")
        self.reject(BOX + "Box(int) x=Box(int8)(4)", "cannot convert Box(int8) to Box(int)")

    def test_phantom_arguments(self):
        source = "generic T\nstruct Empty {}\n"
        self.output(source + "print(sizeof(Empty(int)), Empty(str)())", "1 Empty()\n")
        self.reject(source + "print(Empty())", "cannot infer type argument 'T'")

    def test_inferred_and_explicit_constructors(self):
        source = """
generic T
class Item {
    T value
    Item(T x) { value = x }
    T item() { return value }
}
"""
        self.output(source + 'print(Item(3).item(), Item("x").item(), Item(int8)(5).item())', "3 x 5\n")
        self.reject(source + "print(Item(int8)(130))", "literal does not fit int8")
        self.reject(source.replace("value = x", "if false { value = x }") + "print(Item(2))", "may be uninitialized")

    def test_constructor_specialization_without_type_in_parameters(self):
        source = """
generic T
class Items {
    list(T) values
    int capacity
    Items(int capacity = 0) { values = []; this.capacity = capacity }
    push(T item) { print(item) }
}
"""
        self.output(source + """
x = Items(int8)(12)
y = Items(str)(12)
x.values.append(5)
y.values.append("abc")
print(x.values, y.values)
z = Items(capacity=2)
z.push("z")
for i in 1..3 { x.push((int8)i) }
""", "[5] [abc]\nz\n1\n2\n3\n")
        self.reject(source + "x = Items(4)\nprint(x)", "cannot infer type argument 'T'")

    def test_empty_collection_type_from_mutating_use(self):
        source = "generic T\nclass Store { list(T) values }\n"
        self.output(source + """
a = Store([])
a.values.append("ok")
b = Store([])
b.values = [1, 2, 3]
print(a.values, b.values)
""", "[ok] [1, 2, 3]\n")
        self.reject(source + 'x=Store([])\nx.values.append(1)\nx.values.append("bad")', "cannot convert")

    def test_structural_and_explicit_interface_receivers(self):
        source = """
interface Measure { uint64 size() }
generic T
class Width {
    T value
    uint64 bytes() { return sizeof(T) }
    uint64 size() { return this.bytes() }
}
use(dyn Measure x) { return x.size() }
a = Width(int8)(5)
b = Width(uint64)(7)
list(dyn Measure) xs = [a, b]
print(use(b), use(a))
for x in xs { print(x.size()) }
"""
        for kind in ("", "explicit ", "sealed "):
            with self.subTest(kind=kind):
                text = source.replace("interface", kind + "interface")
                if kind:
                    text = text.replace("class Width {", "class Width implements Measure {")
                self.output(text, "8 1\n1\n8\n")
        self.reject(source.replace("return this.bytes()", "return value").replace("uint64 size() {", "T size() {"),
                    "requires a common method signature")

    def test_structural_constraints(self):
        source = """
generic T
class Box { T value; T get() { return value } }
generic T = { int get() }
read(T x) { return x.get() }
"""
        self.output(source + "print(read(Box(4)))", "4\n")
        self.reject(source + 'print(read(Box("z")))', "requires int")

    def test_invariants_after_instantiation(self):
        source = "generic T\nstruct Span { T start; T end; invariant start <= end }\n"
        self.output(source + "s=Span(1,2)\ns.end=4\nprint(s)", "Span(start=1, end=4)\n")
        self.reject(source + "s=Span(3,1)", "constant construction violates the invariant")
        self.fails(source + "xs=[Span(1,3)]\nxs[0].start=4", "InvariantFailed")

    def test_overloads_properties_and_sort(self):
        source = """
generic T
class Count {
    T current
    T get value() { return current }
    set value(T v) { current = v }
    operator +(T v) { return Count(current + v) }
    operator +(Count(T) other) { return Count(current + other.current) }
    operator +=(T v) { current += v }
    bool operator <(Count(T) other) { return current < other.current }
}
"""
        self.output(source + """
x = Count(int8)(3)
x.value = 5
x += 1
print(x.value, (x + 2).value, (x + Count(int8)(5)).value)
xs = [Count(3), Count(1), Count(2)]
xs.sort()
print(xs[0].value, xs[1].value, xs[2].value)
""", "6 8 11\n1 2 3\n")
        self.reject(source + "x=Count(int8)(1)\nx.value=128", "does not fit int8")

    def test_indexers_and_reference_counts(self):
        self.output("""
generic T
class Bag {
    list(T) values
    get operator [](int i) { return values[i] }
    set operator [](int i, T x) { values[i] = x }
}
x=Bag(["left", "right"])
y=copy(x)
for i in 1..300 { x[0] = "new" + str(i) }
print(x[0], y[0])
""", "new300 left\n")

    def test_borrowed_rest_parameters(self):
        self.output(BOX + """
generic T
T panic first(Box(T) ...values) { return values[0].value }
print(first(Box(1), Box(2)), first(Box("ok"), Box("no")))
""", "1 ok\n")

    def test_import_visibility_and_edits(self):
        helper = self.work / "types.q"
        helper.write_text(BOX)
        code = '#from "types.q" import Box\nBox(int) x=Box(3)\nprint(x.value)'
        self.output(code, "3\n")
        helper.write_text(BOX.replace("T value", "private T value"))
        self.reject(code, "private field")
        helper.write_text(BOX.replace("T value", "T tag"))
        self.reject(code, "no field 'value' on Box(int)")
        helper.write_text(BOX)
        self.output(code, "3\n")

    def test_cold_and_warm_after_layout_edits(self):
        source = BOX + "x = Box(int8)(6)\nprint(sizeof(Box(int8)), x.value)\n"
        for text in (source, source.replace("int8", "int64"), source.replace("Box", "Cell")):
            self.source(text)
            self.command("build", "-j1")
            previous = (self.work / "main").read_bytes()
            for options in (("-j4",), ("-j4", "--no-cache")):
                self.command("build", *options)
                self.assertEqual((self.work / "main").read_bytes(), previous)

    def test_generic_tuple_arguments_and_results(self):
        source = """
generic T
(T, T) duplicate(T x) { return x, x }
generic T
T first((T, T) pair) { return pair.0 }
"""
        self.output(source + 'print(first(duplicate(5)), first(duplicate("ok")))', "5 ok\n")
        self.reject(source + 'print(first((1, "ok")))', "requires the same type")
        self.reject(source + "print(first((1, 2, 3)))", "too many fields")

    def test_named_generic_outputs(self):
        source = """
generic T
(T lo, T hi) duplicate(T value) { lo = value; hi = value }
"""
        self.output(source + 'print(duplicate((1,"x")), duplicate([1,2]))',
                    "(lo=(1, x), hi=(1, x)) (lo=[1, 2], hi=[1, 2])\n")
        self.reject(source.replace("hi = value", "") + "print(duplicate(3))", "named result 'hi' may be uninitialized")
        self.reject(source + "xs=[1,2]\nxs,ys=duplicate(xs)\nprint(xs,ys)", "may read the argument after writing")

    def test_nested_generic_tuple_context(self):
        self.output(BOX + """
generic T
(Box(T) item, T other) split(T x) { item = Box(x); other = x }
generic T
T first((Box(T), T) pair) { return pair.0.value }
generic T
Box((T,T)) wrap(T x) { return Box((x, x)) }
print(split(8), first((Box("a"), "b")), wrap(4).value)
""", "(item=Box(value=8), other=8) a (4, 4)\n")

    def test_generic_tuple_field_inference(self):
        source = """
generic T
struct Data { (T label, int8 size) pair }
generic T
T read((T label, int8 size) pair) { return pair.label }
"""
        self.output(source + 'print(Data(("abc", 3)), read(("q", 1)))', "Data(pair=(label=abc, size=3)) q\n")
        self.reject(source + 'print(Data(("abc", 300)))', "does not fit int8")
        self.reject(source + 'print(read((other=4,size=2)))', "expected tuple field 'label'")

    def test_nested_type_argument_constraints(self):
        self.output(BOX + """
generic T = {
    int id
}
class Tagged { T value }
struct Key { int id }
print(Tagged(Key(3)).value.id, Box((1,2)).value)
""", "3 (1, 2)\n")

    def test_generic_names_and_aliases(self):
        source = BOX + "type Tiny = Box(int8)\n"
        self.output(source + "Tiny x=Tiny(8)\nprint(x.value, sizeof(Tiny), sizeof(Box(int8)))", "8 1 1\n")
        self.reject(source + "Tiny y = Tiny(256)", "does not fit int8")

    def test_stress_multiple_type_arguments(self):
        arguments = ", ".join(f"T{j}" for j in range(64))
        fields = "; ".join(f"T{j} x{j}" for j in range(64))
        values = ", ".join(str(j) for j in range(64))
        source = f"generic {arguments}\nstruct Wide {{ {fields} }}\n"
        self.output(source + f"x=Wide({values})\nprint(x.x63,x.x0)", "63 0\n")
        self.reject(source.replace(arguments, arguments + ", Z") + "print(1)", "too many generic parameters")

    def test_recursive_instantiation_limit(self):
        self.reject("""
generic T
struct Depth { Depth((T,T)) child }
print(sizeof(Depth(int)))
""", "recursive generic record expansion")

    def test_managed_fixed_rows_shared_with_a_worker(self):
        self.output(BOX + """
generic T
worker(Box(T) xs[2]) { return xs[1].value }
Box(str) xs[2] = [Box("x"), Box("y" + "z")]
h = thread.start(worker, xs)
xs[1].value = "changed"
print(thread.join(h), xs[1].value)
""", "yz changed\n")

    def test_no_implicit_trust_or_owner_erasure(self):
        self.reject(BOX + "tainted int raw=3\nx=Box(raw)\nint safe=x.value\nprint(safe)", "tainted input")
        self.reject(BOX + """
linear(close) struct Handle { int id }
close(Handle h) { _ = destruct h }
print(Box(Handle(3)))
""", "cannot use a borrowed, linear or opaque generic argument")
        self.reject(BOX + """
interface Speaker { str speak() }
bad(dyn Speaker x) { return Box(x) }
print(1)
""", "dynamic borrow cannot escape")

    def test_formatting_rechecks_applications(self):
        self.source(BOX + """
generic T
Box(T) wrap(T x){return Box(T)(x)}
print(wrap(7).value,Box(int)(5).value)
""")
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, b"7 5\n")
