from support import CompilerCase


class Patterns(CompilerCase):
    shape = "union Shape { Circle(float r); Rect(float w, float h) }\n"

    def test_payload_match(self):
        self.output(self.shape + """
area(s) {
    return match s {
        Circle(r) => 3.0 * r * r
        Rect(w, h) => w * h
    }
}
print(area(Rect(3, 5)), area(Circle(2)), Circle(2).tag(), Rect(2, 3).tag())
print(sizeof(Shape), alignof(Shape))
""", "15.0 12.0 0 1\n12 4\n")

    def test_guard_and_order(self):
        self.output(self.shape + """
guard(v) { print("guard", v); return v > 3 }
once() { print("subject"); return Rect(1, 4) }
match once() {
    Circle(r) if guard(r) => print(0)
    Rect(w, _) if guard(w) => print(1)
    Rect(_, h) if guard(h) => print(2)
    _ => print(3)
}
""", "subject\nguard 1.0\nguard 4.0\n2\n")

    def test_shared_bindings(self):
        self.output("""
union Pair { A(int a, int b); B(int x, int y); C() }
f(p) {
    return match p {
        A(u, v) | B(v, u) if u > v => u
        A(_, w) | B(w, _) => w
        C => 0
    }
}
print(f(A(3, 5)), f(B(2, 4)), f(C()))
""", "5 4 0\n")
        self.reject(self.shape + "match Circle(2) { Circle(x) | Rect(y, _) => print(x) }", "same names")
        self.reject(self.shape + "match Circle(2) { Circle(x) | Rect(_, _) => print(x) }", "same names")
        self.reject("union U { A(int x); B(str s) }\nmatch A(1) { A(a) | B(a) => print(a) }",
                    "incompatible types")
        self.reject(self.shape + "match Rect(2, 3) { Rect(x, x) => print(x) _ => {} }", "duplicate binding")

    def test_nested_union_and_copy(self):
        self.output("""
union Leaf { Text(str name); Count(int n) }
union Wrap { Empty(); Full(Leaf item) }
union Outer { Other(int n); Packet(Wrap item) }
describe(Outer x) {
    return match x {
        Packet(Full(Text(name))) => name
        Packet(Full(Count(n))) | Other(n) => str(n)
        Packet(Empty()) => "?"
    }
}
a = Packet(Full(Text("ab" + "c")))
b = Packet(Full(Count(5)))
print(a.tag(), b.tag(), Packet(Empty()).tag(), Other(7).tag())
print(describe(a), describe(b), describe(Packet(Empty())), describe(Other(7)))
print(copy(a) == a, b == a, copy(b) != a)
print(sizeof(Outer), sizeof(Wrap), sizeof(Leaf))
""", "6 7 4 0\nabc 5 ? 7\ntrue false true\n40 40 40\n")

    def test_scalar_matches(self):
        self.output("""
f(s) {
    return match s {
        "IDAT" | "PLTE" => "keep"
        "IEND" => "stop"
        _ => "ignore"
    }
}
g(n) {
    match n {
        -7 | -9 => return 9
        4 => return 1
        _ => return 0
    }
}
print(f("PLTE"), f("xxx"), f("IEND"), g(-7), g(2), g(4))
print(match false { true => 5 false => 2.5 })
""", "keep ignore stop 9 0 1\n2.5\n")
        self.reject('match "x" { "x" => {} }', "non-exhaustive")
        self.reject("match true { true if true => {} false => {} }", "non-exhaustive")
        self.reject("match true { true => {} true => {} _ => {} }", "duplicate boolean")
        self.reject('x = [1]\nmatch x { _ if x.pop() > 0 => {} _ => {} }', "immutable")

    def test_layout(self):
        self.output("""
packed unsigned char union Event { A(int x) = 17; B(uint8 y) = 255 }
int union Code { Ok() = 0; Missing() = -10 }
union Sparse { No() = 0; Yes() = 65535 }
print(A(1).tag(), B(2).tag(), Missing().tag(), Yes().tag())
print(sizeof(Event), alignof(Event), sizeof(Code), sizeof(Sparse))
print(match A(4) { A(n) => n B(y) => y })
""", "17 255 -10 65535\n5 1 4 2\n4\n")
        self.reject("unsigned char union U { A() = 256 }", "outside its integer range")
        self.reject("int8 union U { A() = -129 }", "outside its integer range")
        self.reject("union U { A() = 7; B() = 7 }", "duplicate union tag")
        self.reject("union U { A(); B() = 7 }", "specify every union tag")
        self.reject("union U { A(); A() }", "duplicate or reserved variant")
        self.reject("union U {}", "at least one variant")
        self.reject("union U { Recur(U u) }", "no finite layout")

    def test_exhaustiveness(self):
        for pattern, reason in [
            ("Circle(_) => {}", "missing 'Rect'"),
            ("Circle(r) if r > 0 => {} Rect(_, _) => {}", "missing 'Circle'"),
            ("Rect(_, _) => {} Rect(_, _) => {} _ => {}", "unreachable variant"),
            ("Circle(_) => {} _ => {} Rect(_, _) => {}", "unreachable arm"),
            ("Line(x) => print(x) _ => {}", "unknown variant"),
            ("Rect(_) => {} _ => {}", "needs 2 fields"),
            ("Circle(_, _) => {} _ => {}", "too many fields")
        ]:
            with self.subTest(pattern=pattern):
                self.reject(self.shape + "match Circle(4) { " + pattern + " }", reason)
        self.reject(self.shape + "print(Circle(2).r)", "use match")
        self.reject(self.shape + "print(Shape())", "using a variant")

    def test_ownership_under_variant_changes(self):
        self.output("""
union U { Row(list(str) data, str name); Mark(int n); Stop() }
next(int n) {
    return match n % 3 {
        0 => Row([str(n), str(n)], str(n))
        1 => Mark(n)
        _ => Stop()
    }
}
run() heap(4096) {
    u = Stop()
    for i in 0..20000 {
        u = next(i)
        assert u == copy(u)
        match u {
            Mark(v) => assert i == v
            Row(xs, name) => assert xs[1] == name
            Stop() => continue
        }
    }
}
run()
""", "")

    def test_outcome_wildcard(self):
        self.output("""
f(int x) { if x == 0 { return err("bad") }; return x, x }
g(int x) { return match f(x) { ok((a, b)) => a + b _ => -1 } }
print(g(3), g(0), match f(2) { err(_) => "bad" _ => "good" })
""", "6 -1 good\n")
        self.reject("f() { return none }\nmatch f() { _ => {} }", "separate none arm")
        self.reject("f(int n) { return 1 / n }\nmatch f(0) { _ => {} }", "separate panic arm")
        self.output('match none { none => print("empty") _ => print("else") }', "empty\n")

    def test_modules(self):
        (self.work / "shape.q").write_text(self.shape)
        self.output('#from "shape.q" import Circle, Rect, Shape\nShape s = Circle(5)\nprint(s, Rect(1, 2))',
                    "Circle(r=5.0) Rect(w=1.0, h=2.0)\n")
        self.output('#import "shape.q" as s\nprint(s.Circle(3).tag())', "0\n")
