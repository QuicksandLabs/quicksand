from support import CompilerCase


class Constructors(CompilerCase):
    def test_class_with_inferred_parameters_and_private_field(self):
        self.output("""
class Animal {
    str name
    str _nickname
    Animal(name, nickname) {
        this.name = name
        this._nickname = nickname
    }
    speak() { return "Baa" }
    get nickname() { return _nickname }
}
a = Animal("Sheep", "Bessie")
print(a.name, a.nickname, a.speak())
""", "Sheep Bessie Baa\n")

    def test_constructor_replaces_dataclass_initializer(self):
        source = """
dataclass Point {
    int x
    int y
    Point(int n) { x = n; y = 2 * n }
}
"""
        self.output(source + "print(Point(5), Point(n = 3))", "Point(x=5, y=10) Point(x=3, y=6)\n")
        self.reject(source + "print(Point(5, 6))", "too many arguments")
        self.reject(source + "print(Point(x = 5))", "unknown argument")
        self.reject(source + "p = Point(5)\nprint(p.Point(1))", "unknown or private method")

    def test_default_parameters_and_sequential_fields(self):
        self.output("""
class Label {
    str text
    int length
    int limit
    Label(int n = 123, int extra = 2) {
        this.text = str(n)
        this.length = this.text.len()
        limit = length + extra
    }
}
print(Label(), Label(extra = 4, n = 10))
""", "Label(text=123, length=3, limit=5) Label(text=10, length=2, limit=6)\n")

    def test_empty_type_and_custom_generic_constructor(self):
        self.output("""
struct Marker { Marker() { print("init") } }
class Box {
    int n
    generic T
    Box(T x) { n = (int)x }
}
print(Marker(), Box((int8)1), Box(2))
""", "init\nMarker() Box(n=1) Box(n=2)\n")

    def test_all_success_paths_and_partial_failure_cleanup(self):
        self.output("""
class Pair {
    list(int) xs
    int count
    Pair(int n) {
        xs = [n]
        if n < 0 { err("negative") }
        if n == 0 { count = 1; return }
        xs.append(n + 1)
        count = xs.len()
    }
}
run() heap(4096) {
    for i in 0..3000 {
        match Pair(-1) { ok(_) => assert false err(_) => continue }
    }
    print(Pair(0), Pair(5))
}
run()
""", "Pair(xs=[0], count=1) Pair(xs=[5, 6], count=2)\n")

    def test_initialization_on_branches_loops_and_tuple_writes(self):
        self.output("""
class Pair {
    int x
    int y
    Pair(bool b) {
        if b {
            this.x, this.y = 1, 2
        } else {
            while true { x = 2; break }
            y = x + 1
        }
    }
}
print(Pair(false), Pair(true))
""", "Pair(x=2, y=3) Pair(x=1, y=2)\n")

    def test_definite_initialization_across_incoming_paths(self):
        for left in range(4):
            for right in range(4):
                with self.subTest(left=left, right=right):
                    source = "class A { int x; int y; A(bool b) { if b { "
                    source += "x = 1; " if left & 1 else ""
                    source += "y = 2; " if left & 2 else ""
                    source += "} else { "
                    source += "x = 3; " if right & 1 else ""
                    source += "y = 4; " if right & 2 else ""
                    source += "} } }\nprint(A(true), A(false))"
                    if left == right == 3:
                        self.output(source, "A(x=1, y=2) A(x=3, y=4)\n")
                    else:
                        self.reject(source, "may be uninitialized")

    def test_all_sixty_four_field_bits(self):
        fields = "; ".join(f"int n{i}" for i in range(64))
        init = "; ".join(f"n{i} = {i}" for i in range(64))
        source = f"struct Wide {{ {fields}; Wide() {{ {init} }} }}\nw = Wide()\nprint(w.n0, w.n63)"
        self.output(source, "0 63\n")
        for index in [0, 31, 32, 63]:
            with self.subTest(index=index):
                self.reject(source.replace(f"n{index} = {index}", ""), f"field 'n{index}'")

    def test_uninitialized_reads_and_receiver_escape(self):
        for body in [
            "x = x + 1",
            "x++",
            "this.x++",
            "print(this); x = 1",
            "print(this.x); x = 1",
            "pass(this); x = 1",
            "this.show(); x = 1",
            "if n < 0 { return }; x = 1",
            "for i in 0..n { x = i }",
            "if false { x = 1 }",
        ]:
            with self.subTest(body=body):
                self.reject("""
class A {
    int x
    A(int n) { BODY }
    show() { print(x) }
}
pass(A a) { print(a) }
print(A(2))
""".replace("BODY", body), "may be uninitialized")
        self.reject("""
class A {
    list(int) xs
    A() { xs.append(7); xs = [1] }
}
print(A())
""", "may be uninitialized")

    def test_rejected_constructor_forms(self):
        for declaration, message in [
            ("A() { x = 1 }; A(int n) { x = n }", "duplicate constructor"),
            ("A() { this = A() }", "initialize the fields"),
            ("A() { return 1 }", "constructor cannot return a value"),
            ("A() ensures old(x) == 1 { x = 1 }", "no prior receiver"),
            ("A() { x, this.x = 1, 2 }", "overlapping tuple assignment"),
        ]:
            with self.subTest(declaration=declaration):
                self.reject("class A { int x; " + declaration + " }\nprint(A())", message)

    def test_contracts_and_context(self):
        self.output("""
class Count {
    int x
    Count(int n) requires n >= 0 ensures result.x >= old(n) { x = rand() + n }
}
apply (rand = () { return 11 }) {
    print(Count(4))
    match Count(-1) { ok(_) => assert false panic(e) => print(e) }
}
apply (rand = () { return 2 }) { print(Count(4)) }
""", "Count(x=15)\nPreconditionFailed\nCount(x=6)\n")

    def test_private_constructor_and_factory(self):
        (self.work / "types.q").write_text("""
class Secret {
    str _name
    private Secret(str name) { _name = name }
    get name() { return _name }
}
create(str name) { return Secret(name) }
""")
        self.output('#import "types.q" as t\np = t.create("abc")\nprint(p.name)', "abc\n")
        self.reject('#from "types.q" import Secret\nprint(Secret("abc"))', "private constructor")
        self.reject('#import "types.q" as t\nprint(t.Secret("abc"))', "private constructor")


class BaseInitialization(CompilerCase):
    def test_automatic_base_once_for_custom_and_generated(self):
        self.output("""
class A {
    int x
    A(int n = 8) { print("base"); x = n }
}
class B extends A { int y }
class C extends A { int z; C(int n) { z = n + x } }
print(B(6))
print(C(7))
""", "base\nB(x=8, y=6)\nbase\nC(x=8, z=15)\n")

    def test_base_before_derived_fields(self):
        header = "class A { int x }\nclass B extends A { int y; B(int n) { "
        trailer = " } }\nprint(B(5))"
        self.output(header + "x = n; y = 2 * x" + trailer, "B(x=5, y=10)\n")
        self.reject(header + "y = n; x = n" + trailer, "initialize base fields")
        self.reject(header + "if n > 0 { x = n }; y = n; x = 1" + trailer, "initialize base fields")

    def test_dynamic_receiver_is_not_a_constructor_parameter(self):
        self.output("""
dyn class Shape {
    int x
    Shape(int n = 1) { x = n }
    int get area() { return x }
}
dataclass Square extends Shape { int y; int get area() { return y } }
read(dyn Shape s) { return s.area }
print(read(Square(6)), read(Shape()))
""", "6 1\n")

    def test_unavailable_base_initializers(self):
        self.reject("""
class A { int x; A(int n) { x = n } }
class B extends A { int y }
print(B(5))
""", "requires explicit base initialization")
        self.reject("""
class A { int x }
dataclass B extends A { int y }
print(B(5))
""", "requires a parameterless initializer")
        (self.work / "types.q").write_text("class A { int x; private A() { x = 3 } }")
        self.reject("""
#from "types.q" import A
dataclass B extends A { int y }
print(B(5))
""", "private base constructor")
        self.reject("class A {}\nstruct B extends A {}", "structs do not support inheritance")
        self.reject("struct A {}\nclass B extends A {}", "structs do not support inheritance")

    def test_field_defaults(self):
        self.output("""
class CounterState { total = 0 }
dataclass Point { x = 1; y = 2.5; label = "pt"; on = true; int z = -4 }
struct Box { list(int) items = []; int count }
class Sized {
    int limit = 10
    int used
    Sized(int n) { used = n; limit = limit + n }
}
class B { int a = 1 }
class C extends B { int c = 2 }
print(CounterState(), CounterState(total = 7))
print(Point(), Point(x = 9, label = "q"), Point(3, 4.0, "r", false, 6))
b = Box(count = 2)
print(b.items.len(), b.count)
print(Sized(4), C(), C(a = 5))
""", "CounterState(total=0) CounterState(total=7)\n"
     "Point(x=1, y=2.5, label=pt, on=true, z=-4) Point(x=9, y=2.5, label=q, on=true, z=-4) "
     "Point(x=3, y=4.0, label=r, on=false, z=6)\n0 2\nSized(limit=14, used=4) C(a=1, c=2) C(a=5, c=2)\n")

    def test_field_default_limits(self):
        self.reject("class E { xs = [] }\nprint(E())", "an empty list field default needs a declared type")
        self.reject("f() { return 3 }\nclass E { int x = f() }\nprint(E())",
                    "a field default other than a number, bool, string or empty list literal")
        self.reject("class E { int x = 1; int y }\nprint(E())", "missing field in E construction")
