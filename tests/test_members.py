from support import CompilerCase


class Operators(CompilerCase):
    def test_vector_arithmetic_and_canonical_names(self):
        self.output("""
dataclass Vec2 {
    double x
    double y
    operator +(Vec2 other) { return Vec2(x + other.x, y + other.y) }
    operator -(Vec2 other) { return Vec2(x - other.x, y - other.y) }
    operator -() { return Vec2(-x, -y) }
    operator *(double k) { return Vec2(x * k, y * k) }
}
operator *(double k, Vec2 v) { return v * k }
a = Vec2(1.0, 2.0)
b = a + Vec2(3.0, 4.0) * 2.0
c = 0.5 * b
a += b
print(a, b, c)
print(-c, b - a, a.add(b))
""", "Vec2(x=8.0, y=12.0) Vec2(x=7.0, y=10.0) Vec2(x=3.5, y=5.0)\n"
     "Vec2(x=-3.5, y=-5.0) Vec2(x=-1.0, y=-2.0) Vec2(x=15.0, y=22.0)\n")
        listing = self.command("lower").stdout
        self.assertIn(b"Vec2 mul(double k, Vec2 v)", listing)
        self.assertIn(b"Vec2 mul(Vec2 this, double k)", listing)
        self.assertIn(b"Vec2 neg(Vec2 this)", listing)
        self.assertIn(b"Vec2 add(Vec2 this, Vec2 other)", listing)

    def test_floor_division_and_modulo(self):
        self.output("""
struct V {
    int x
    operator floordiv(int k) { return V(floordiv(x, k)) }
    operator %(int k) { return V(x % k) }
    operator /(int k) { return x / k }
}
v = V(11)
print(floordiv(v, 3), v.floordiv(2), v / 2, floordiv(10, 5))
v %= 4
print(v)
""", "V(x=3) V(x=5) 5.5 2\nV(x=3)\n")

    def test_bitwise_and_compound_fallback(self):
        self.output("""
struct Bits {
    int x
    operator &(int k) { return Bits(x & k) }
    operator |(int k) { return Bits(x | k) }
    operator ^(int k) { return Bits(x ^ k) }
    operator <<(int k) { return Bits(x << k) }
    operator >>(int k) { return Bits(x >> k) }
    operator ~() { return Bits(~x) }
}
a = Bits(7)
a <<= 2
a >>= 1
a |= 1
a ^= 4
a &= 7
print(a, ~a)
""", "Bits(x=3) Bits(x=-4)\n")

    def test_compound_override_and_inherited_prefix(self):
        self.output("""
class Counter {
    int x
    operator +=(int n) ensures x == old(x) + n + 10 { x += n + 10 }
    operator +(int n) { return Counter(x + n) }
}
class Named extends Counter { str name }
a = Named(1, "a")
a += 2
print(a, a + 5)
""", "Named(x=13, name=a) Counter(x=18)\n")

    def test_generic_specialization_and_default_equality(self):
        self.output("""
dataclass V {
    int x
    operator +(V other) { return V(x + other.x) }
}
combine(a, b) { return a + b }
print(combine(V(3), V(2)) == V(5), combine(1, 2), combine("a", "b"))
""", "true 3 ab\n")

    def test_most_specific_inherited_operator(self):
        self.output("""
class A { int x; operator +(A y) { return x + y.x } }
class B extends A { operator +(B y) { return x + y.x + 100 } }
print(A(1) + B(2), B(2) + A(1), B(1) + B(2))
print(B(5).add(A(1)), B(5).add(B(1)))
""", "3 3 103\n6 106\n")

    def test_concrete_over_inferred_and_contextual_float(self):
        self.output("""
struct Scale {
    float x
    operator *(float k) { return Scale(x * k) }
    operator +(int k) { return k + 1 }
    operator +(k) { return k }
}
s = Scale(4)
print(s * 2.0, s + 1, s + "ok", s.add(4), s.add(true))
""", "Scale(x=8.0) 2 ok 5 true\n")

    def test_derived_and_explicit_comparisons(self):
        self.output("""
struct N {
    int x
    operator ==(N b) { return x % 8 == b.x % 8 }
    operator <(N b) { return x < b.x }
    operator >=(N b) { return x <= b.x }
}
a = N(1)
b = N(9)
print(a == b, a != b, a < b, a > b, a <= b, a >= b, a < b < N(12))
""", "true false true false true true true\n")

    def test_comparison_order_and_single_evaluation(self):
        self.output("""
class A {
    int x
    operator <(A b) { print(x, b.x); return x < b.x }
}
z(int k) { print(k); return A(k) }
print(z(1) > z(2))
print(z(3) <= z(4))
print(z(5) >= z(6))
print(z(7) < z(8) < z(9))
print(z(2) < z(1) < z(0))
""", "1\n2\n2 1\nfalse\n3\n4\n4 3\ntrue\n5\n6\n5 6\nfalse\n"
     "7\n8\n7 8\n9\n8 9\ntrue\n2\n1\n2 1\nfalse\n")

    def test_membership_calls_container(self):
        self.output("""
struct Box { int x; operator in(int8 n) { return x == n } }
print(3 in Box(3), 4 not in Box(3), Box(3).contains(3))
""", "true true true\n")

    def test_derived_comparison_literal_hints(self):
        self.output("""
class V {
    int x
    operator <(uint64 k) { return (uint64)x < k }
    operator ==(uint64 k) { return (uint64)x == k }
}
v = V(2)
print(v >= 3, 4 > v, v < 5, v != 2)
""", "false true true false\n")

    def test_interleaved_text_operations(self):
        self.output("""
struct V { int x }
operator +(str s, V v) { return s + str(v.x) }
a = "a"
a = a + "b" + V(2) + "c"
a += V(3)
print(a, "x" + "y" + V(1))
""", "ab2c3 xy1\n")

    def test_nested_text_and_operator_result_context(self):
        self.output("""
struct V { int x; operator +(V k) { return V(x + k.x) } }
operator +(V k, str s) { return str(k.x) + s }
operator +(str s, V k) { return str(k.x) + s }
operator *(float k, V v) { return str(k) }
str x = V(1) + V(2) + "x"
y = "a"
y += V(2) + V(3)
str z = 2.0 * V(2)
print(x, y, z)
""", "3x 5a 2.0\n")

    def test_precomputed_list_operand_precedes_mutation(self):
        self.output("""
struct V { int n }
operator +(list(int) xs, V v) { return xs.len() + v.n }
xs = [1, 2, 3]
print(xs + V(xs.pop()), xs)
""", "6 [1, 2]\n")

    def test_ambiguous_candidates(self):
        self.reject("""
class A { int x }
class B extends A {}
operator +(A a, B b) { return 1 }
operator +(B a, A b) { return 2 }
print(B(1) + B(1))
""", "ambiguous operator '+'")
        self.reject("""
class A { int x; operator +(A other) { return 1 } }
operator +(A a, A b) { return 2 }
print(A(1) + A(1))
""", "ambiguous operator '+'")

    def test_invalid_declarations(self):
        for symbol in ("!", "||", "&&", "=", "."):
            with self.subTest(symbol=symbol):
                self.reject(f"class A {{ operator {symbol}(A a) {{ return true }} }}", "cannot be overloaded")
        cases = [
            ("operator +(int x, int y) { return x + y }", "record operand"),
            ("class A { operator +() { return 1 } }", "operand count"),
            ("class A { operator +(int x = 3) { return x } }", "default arguments"),
            ("class A { operator ==(A a) { return 1 } }", "must return bool"),
            ("class A { operator +(int x) {} }", "must return a value"),
            ("class A { operator +=(int n) { return n } }", "cannot return a value"),
            ("class A { operator -(int x) { return x }; operator -(int y) { return y } }", "duplicate operator"),
            ("class A { operator +(int x) { return x }; add(int y) { return y } }", "duplicate declaration"),
        ]
        for source, message in cases:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_unsupported_operand_reports_both_types(self):
        source = "struct V { int x; operator +(V other) { return V(x + other.x) } }\nv = V(1)\n"
        self.reject(source + "print(v + 2)", "operator '+' is not defined for V and int")
        self.reject(source + "print(1 + v)", "operator '+' is not defined for int and V")
        self.reject(source + "print(v + 2.0)", "operator '+' is not defined for V and double")


class Properties(CompilerCase):
    def test_circle(self):
        self.output("""
dataclass Circle {
    float _r
    float get radius() { return _r }
    set radius(float value)
        requires value >= 0
    {
        _r = value
    }
    float get area() { return 3.14159 * _r * _r }
}
c = Circle(2.0)
c.radius = 3.0
print(c.area, c.radius)
""", "28.274311 3.0\n")
        listing = self.command("lower").stdout
        self.assertIn(b"get_area(Circle this)", listing)
        self.assertIn(b"set_radius(Circle this, float value)", listing)

    def test_nested_and_inherited_updates(self):
        self.output("""
class A { int x; get value() { return x }; set value(int v) { x = v; return } }
class B extends A { int y }
class Outer { int z; B b }
o = Outer(4, B(1, 2))
o.b.value += 7
o.b.value++
print(o.b.value, o)
""", "9 Outer(z=4, b=B(x=9, y=2))\n")

    def test_string_field_postconditions_and_old(self):
        self.output("""
struct A {
    str label
    set suffix(str v) ensures label.len() == old(label).len() + v.len() { label += v }
}
a = A("x")
a.suffix = "yz"
print(a)
""", "A(label=xyz)\n")

    def test_dynamic_this_keeps_original_receiver(self):
        self.output("""
dyn class Base {
    int get x() { return 1 }
    int read() { return this.x }
}
class Child extends Base { int get x() { return 2 } }
read(dyn Base b) { return b.read() }
print(read(Child()), read(Base()))
""", "2 1\n")

    def test_dynamic_old_field_after_receiver_open(self):
        self.output("""
dyn class Item {
    int x
    int panic get twice() ensures result == old(x) + old(this).x { return x + x }
}
twice(dyn Item a) { return a.twice }
print(twice(Item(4)), twice(Item(13)))
""", "8 26\n")

    def test_interface_and_borrowed_list(self):
        self.output("""
interface Measure { int get value() }
class A { int x; get value() { return x } }
class B { get value() { return 9 } }
read(dyn Measure m) { return m.value }
both(list(dyn Measure) ms) { return ms[0].value, read(ms[1]) }
a = A(3)
b = B()
print(both([a, b]), both([b, a]))
""", "(3, 9) (9, 3)\n")
        self.reject("""
interface Measure { int get value() }
class A { int get_value() { return 9 } }
read(dyn Measure m) { return m.value }
print(read(A()))
""", "required by Measure")

    def test_unsupported_property_access(self):
        self.reject("""
struct A { int x; int get value() { return x } }
a = A(1)
a.value = 7
""", "read-only property")
        self.reject("""
struct A { int x; set value(int v) { x = v } }
a = A(1)
print(a.value)
""", "write-only property")
        self.reject("""
struct A { int x; set value(int v) { x = v } }
let a = A(1)
a.value = 7
""", "immutable binding")

    def test_bad_accessor_signatures_and_conflicts(self):
        for declaration, message in [
            ("get x() { return x }", "conflicts with a field"),
            ("set prop() {}", "one value parameter"),
            ("get prop(int v) { return v }", "takes no parameters"),
            ("int set prop(int v) { x = v }", "cannot return a value"),
            ("get prop() { x = 1; return x }", "immutable binding"),
        ]:
            with self.subTest(declaration=declaration):
                self.reject("struct A { int x; " + declaration + " }", message)


class IndexOperators(CompilerCase):
    def test_grid_get_set_and_update(self):
        self.output("""
class Grid {
    list(int) cells
    int width
    get operator [](int row, int col) { return cells[row * width + col] }
    set operator [](int row, int col, value) { cells[row * width + col] = value }
}
g = Grid([0, 1, 2, 3], 2)
g[1, 1] = 7
g[1, 1] += 1
print(g[1, 1], g)
""", "8 Grid(cells=[0, 1, 2, 8], width=2)\n")

    def test_index_order_once_then_get_rhs_set(self):
        self.output("""
class A {
    int x
    get operator [](int i) { print("get", i); return x }
    set operator [](int i, int n) { print("set", i, n); x = n }
}
idx() { print("idx"); return 0 }
rhs() { print("rhs"); return 4 }
a = A(2)
a[idx()] += rhs()
print(a)
""", "idx\nget 0\nrhs\nset 0 6\nA(x=6)\n")

    def test_literal_context_for_index_and_value(self):
        self.output("""
struct A {
    float x
    get operator [](uint64 i) { return x + (float)i }
    set operator [](uint64 i, float value) { x = value + (float)i }
}
a = A(1)
a[3] = 2.0
a[5] += 2.0
print(a, a[2], a.getitem(3))
""", "A(x=17.0) 19.0 20.0\n")

    def test_list_index_evaluated_before_mutating_rhs(self):
        self.output("""
struct A { int x; set operator [](list(int) i, int value) { x = value + i.len() } }
a = A(1)
keys = [1, 2, 3]
a[keys] = keys.pop()
print(a, keys)
""", "A(x=6) [1, 2]\n")

    def test_rejected_indices(self):
        source = "class A { int x; get operator [](int i) { return x } }\na = A(1)\n"
        self.reject(source + "print(a[-1])", "negative literal")
        self.reject(source + "a[0] = 4", "no matching set operator")
        self.reject(source + "print(a[1, 2])", "no matching get operator")
        self.reject("""
class A { int x; set operator [](int i, int val) { x = val } }
a = A(1)
a[0] += 5
""", "no matching get operator")
        self.reject("a = [1, 2]\nprint(a[0, 1])", "requires exactly one index")
        self.reject(source + "print(a[" + ", ".join(["0"] * 64) + "])", "too many indices")


class MemberContracts(CompilerCase):
    def test_propagated_failures_and_no_partial_commit(self):
        self.output("""
class A {
    int x
    int err get radius() { if x < 0 { err("invalid") }; return x }
    set radius(int n) { x = n; err("failed") }
    set missing(int n) { x = n; return none }
}
fail(A a) { a.radius = 9; return a }
absent(A a) { a.missing = 9; return a }
a = A(-1)
match a.radius { ok(v) => print(v) err(e) => print(e) }
match fail(a) { ok(v) => print(v) err(e) => print(e, a) }
match absent(a) { ok(v) => print(v) none => print("absent", a) }
""", "invalid\nfailed A(x=-1)\nabsent A(x=-1)\n")

    def test_setter_precondition(self):
        self.output("""
class A { int x; void panic set radius(int n) requires n >= 0 { x = n } }
change() { a = A(1); a.radius = -5; return a }
match change() { ok(v) => print(v) panic(e) => print(e) }
""", "PreconditionFailed\n")

    def test_operator_alternatives(self):
        self.output("""
struct A {
    int x
    A? operator +(A other) { if x == 0 { return none }; return other }
    operator -(A other) { err("bad") }
    operator *(A other) requires x > 0 { return A(x * other.x) }
}
a = A(0)
print(a + a ?? A(9))
match a - a { err(e) => print(e) }
match a * a { ok(n) => print(n) panic(e) => print(e) }
""", "A(x=9)\nbad\nPreconditionFailed\n")

    def test_context_and_effects(self):
        self.output("""
struct Box {
    int x
    operator +(int k) { return x + k + rand() }
    get value() { return x + rand() }
}
b = Box(2)
apply (rand = () { return 4 }) { print(b + 3, b.value) }
apply (rand = () { return 9 }) { print(b + 3, b.value) }
""", "9 6\n14 11\n")
        self.reject("""
struct A { int x; operator +(A other) { print(42); return A(9) } }
pure f(A a) { return a + a }
print(f(A(1)))
""", "effect 'io.write' via 'add'")
        self.reject("""
struct V { int x; get value() { return x } }
read(V a) requires a.value > 0 { return a.x }
print(read(V(1)))
""", "contract requires a pure expression")

    def test_mutation_invalidates_alias_and_view(self):
        self.reject("""
struct A { list(int) xs; set value(int n) { xs[0] = n } }
a = A([1])
alias = a
a.value = 5
print(alias)
""", "use of moved value")
        self.reject("""
dyn class A { int x; get value() { return x }; set value(int v) { x = v } }
a = A(1)
dyn A v = a
a.value = 5
print(v.value)
""", "use of moved value")
        self.reject("""
dyn class A { int x; get value() { return x } }
class Outer {
    int y
    A a
    set bump(int n) { dyn A v = a; a = A(n); print(v.value) }
}
o = Outer(4, A(3))
o.bump = 2
""", "use of moved value")

    def test_mutating_syntax_and_taint(self):
        self.reject("""
class A { int x; operator +=(int n) { x += n } }
a = A(2)
a.iadd(5)
""", "requires assignment syntax")
        self.reject("""
class A { int x; set value(int n) { x = n } }
a = A(1)
a.value = (tainted int) 2
""", "tainted input")
        self.reject("""
dyn class A { int x; operator +(int n) { return x + n } }
read(dyn A a) { return a.add(2) }
print(read(A(2)))
""", "unknown or private dynamic method")

    def test_imports_and_overload_cache(self):
        module = self.work / "members.q"
        source = """
struct Box {
    int x
    private set value(int n) { x = n }
    get value() { return x }
    private operator +(int n) { return Box(x + n) }
    operator +(Box other) { return Box(x + other.x) }
}
private operator *(int n, Box b) { return Box(n * b.x) }
operator *(double n, Box b) { return Box((int)n * b.x) }
operator *(Box b, Box c) { return Box(b.x * c.x) }
"""
        module.write_text(source)
        self.output("""
#import "members.q" as m
b = m.Box(4)
print((b + b).value, m.mul(2.0, b), m.mul(b, b), 2.0 * b)
""", "8 Box(x=8) Box(x=16) Box(x=8)\n")
        self.output("""
#from "members.q" import Box, mul
b = Box(4)
print((b + b).value, mul(2.0, b), mul(b, b), 2.0 * b)
""", "8 Box(x=8) Box(x=16) Box(x=8)\n")
        module.write_text(source.replace("x + other.x", "x + 10 + other.x"))
        expected = b"18 Box(x=8) Box(x=16) Box(x=8)\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.assertEqual(self.command("run", "--no-cache").stdout, expected)
        imported = '#from "members.q" import Box\nb = Box(4)\n'
        self.reject(imported + "print(b + 1)", "private operator")
        self.reject(imported + "b.value = 2", "private property")
        self.reject(imported + "operator -(Box a, Box b) { return a.x - b.x }", "record operand")
