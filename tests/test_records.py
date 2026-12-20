from support import CompilerCase


class Records(CompilerCase):
    def test_call_and_unpack(self):
        self.output("""
(int, str) err lookup(int x) { return x, "item" + str(x) }
let (key, label) = lookup(7)
let _, second = lookup(45)
let result = lookup(9)
print(key, label, second, result.0, result.1)
""", "7 item7 item45 9 item9\n")

    def test_simultaneous_assignment(self):
        self.output("""
a, b, c = "a" + "1", "b" + "2", "c" + "3"
for i in 1..10000 { a, b, c = c, a, b }
print(a, b, c)
""", "c3 a1 b2\n")
        self.reject("a, a = 1, 2", "overlapping tuple assignment")
        self.reject("a, b = 1", "destructuring requires a tuple")
        self.reject("a, b = 1, 2, 3", "tuple pattern needs 3 elements")
        self.reject("let (a, b) = 1, 2\na = 3", "immutable")

    def test_tuple_shape(self):
        self.output("""
(int lo, int hi) bounds(int a, int b) { return (lo = a, hi = b) }
p = bounds(5, 8)
print(p, p.hi, p.0, p.len(), (42,), (p, p).1.1)
""", "(lo=5, hi=8) 8 5 2 (42,) 8\n")
        self.reject("print((1, 2).2)", "tuple position out of range")
        self.reject("print((lo=4, lo=2))", "duplicate tuple field")
        self.reject("print((lo=4, hi=2).missing)", "no field")

    def test_nested_return_and_branch(self):
        self.output("""
struct Box { str label; list(int) data }
struct Pair { Box a; Box b }
make(int n) { return Box("item" + str(n), [n, 4, 5]) }
pick(a, b, bool flag) { return a if flag else b }
f(bool flag) {
    a = Pair(make(1), make(2))
    b = Pair(make(3), make(4))
    return pick(a, b, flag)
}
p = f(false)
p.a.label = "changed"
print(p.a.label, p.b.data.sum(), f(true).b.label, p == f(false), f(true) != f(false))
""", "changed 13 item2 false true\n")

    def test_match_result_and_coalesce(self):
        self.output("""
dataclass Value { str key; int payload }
read(int x) { if x < 0 { return none }; return Value(str(x), x) }
fallback() { return Value("fallback", 12) }
f(int x) {
    return match read(x) {
        ok(v) => v
        none => fallback()
    }
}
print(f(2), f(-2), read(-1) ?? fallback())
""", "Value(key=2, payload=2) Value(key=fallback, payload=12) Value(key=fallback, payload=12)\n")

    def test_field_ownership(self):
        code = "struct Person { str name; int id }\na = Person(\"A\", 1)\n"
        self.reject(code + "b = a\nb.id += 1\nprint(a)", "moved value")
        self.output(code + "b = copy(a)\nb.name = \"B\"\nprint(a.name, b.name)", "A B\n")
        self.reject("struct P { int n }\nlet a = P(1)\na.n = 3", "immutable")

    def test_frame_cleanup(self):
        self.output("""
struct Batch { list(str) items; str id }
make(int i) { return Batch(["item" + str(i), "end"], str(i)) }
run() heap(4096) {
    for i in 0..10000 {
        v = make(i)
        if i % 2 == 0 { continue }
        assert v.items[0] == "item" + v.id
    }
}
run()
""", "")

    def test_field_iteration_borrows_root(self):
        code = "struct Row { list(int) data }\nr = Row([1, 2])\n"
        self.reject(code + "for x in r.data { r.data = []; print(x) }", "borrowed")
        self.reject(code + "for x in r.data { r = Row([]); print(x) }", "borrowed")
        self.output(code + "for x in r.data { x *= 3 }\nprint(r.data)", "[3, 6]\n")

    def test_layout_and_evaluation(self):
        self.output("""
struct Tree { Branch left; Branch right; char code }
struct Branch { char key; int value }
side() { print("effect"); return Branch(0, 9) }
print(sizeof(Branch), sizeof(Tree), alignof(Tree), sizeof(side()), sizeof((1, 2)))
""", "8 20 4 8 8\n")
        self.reject("struct A { B b }\nstruct B { A a }", "no finite layout")
        self.reject("struct Node { Node next }", "no finite layout")
        self.reject("\n".join(f"struct T{i} {{ T{i+1} x }}" for i in range(160)) +
                    "\nstruct T160 { int x }", "too deep")
        self.reject("struct T0 { int x }\n" +
                    "\n".join(f"struct T{i+1} {{ T{i} a; T{i} b }}" for i in range(11)), "too many fields")

    def test_private_and_imported(self):
        (self.work / "model.q").write_text("""
class Record {
    int _id
    id() { return this._id }
    _internal() { return 7 }
}
new(int key) { return Record(key) }
struct Open { int n }
""")
        imports = '#from "model.q" import new, Record, Open\n'
        self.output(imports + "Record obj = new(12)\nprint(obj.id(), Open(7))", "12 Open(n=7)\n")
        self.output('#import "model.q" as m\nprint(m.Open(8), m.new(12).id())', "Open(n=8) 12\n")
        self.reject(imports + "print(new(1)._id)", "private field")
        self.reject(imports + "new(1)._internal()", "private method")
        self.reject(imports + "Record(3)", "private field")
        self.reject(imports + "print(new(4))", "private field")

    def test_field_diagnostics(self):
        data = "dataclass Point { int x; int y }\n"
        self.output(data + "print(Point(y=3, x=8))", "Point(x=8, y=3)\n")
        for call, message in [
            ("Point(1)", "missing field"),
            ("Point(1, 2, 3)", "too many fields"),
            ("Point(x=1, x=2)", "duplicate field"),
            ("Point(foo=1, y=2)", "no field"),
            ('Point("bad", 2)', "cannot convert"),
            ("Point(1, 2).z", "no field"),
            ("Point(1, 2).f()", "unknown or private method")
        ]:
            with self.subTest(call=call):
                self.reject(data + "print(" + call + ")", message)
        self.reject("struct Bad { int x; bool x }", "duplicate field")
        self.reject("struct Bad { void x }", "void record field")
        self.reject(data + "class Point {}", "duplicate type")
