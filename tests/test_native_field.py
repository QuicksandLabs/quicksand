import random

from support import CompilerCase
from test_native_abi import body


class ScalarFields(CompilerCase):
    pair = "struct Point { int x; int y }\n"
    make = pair + """make(int x, int y) {
    scalar p = Point(x, y)
    p.y += p.x
    return p
}
q = make(4, 3)
print(q.x, q.y)
"""

    def assembly(self, name="make", target="v1"):
        code = self.command("build", "--asm", "--target=" + target).stdout.decode()
        return body(code, name)

    def test_direct_registers_and_deterministic_rebuild(self):
        self.output(self.make, "4 7\n")
        lower = self.command("lower").stdout
        self.assertIn(b"scalar p, 2 independent fields", lower)
        self.assertIn(b"return scalar fields directly", lower)
        code = self.assembly()
        self.assertNotIn("<rt_result>", code)
        self.assertNotIn("<rt_enter>", code)
        self.assertNotIn("sub rsp", code)
        self.assertEqual(code.count("mov qword [r13"), 2)
        first = (self.work / "main").read_bytes()
        for options in [("-j1",), ("--no-cache",)]:
            self.command("build", "--target=v1", *options)
            self.assertEqual((self.work / "main").read_bytes(), first)
        self.assertEqual(self.command("lower").stdout, lower)

    def test_explicit_and_build_records_preserve_lowering(self):
        self.source(self.make)
        record = self.command("build", "--diff").stdout
        self.assertIn(b"scalar p, 2 independent fields", record)
        self.assertIn(b"return scalar fields directly", record)
        explicit = self.command("explicit", "--observed", "--level=bindings").stdout
        self.assertIn(b"scalar mut Point p", explicit)
        self.output(explicit, "4 7\n")
        self.source(self.make.replace("scalar ", ""))
        record = self.command("build", "--diff").stdout
        self.assertIn(b"return contiguous fields directly", record)
        self.assertNotIn(b"scalar p,", self.command("lower").stdout)

    def test_qualifier_order_scopes_and_identifier(self):
        self.output(self.pair + """
let scalar Point p = Point(1, 2)
scalar mut q = Point(11, 12)
mut scalar Point r = Point(21, 22)
scalar let s = Point(31, 32)
let scalar t = Point(41, 42)
scalar let u = Point(51, 52)
q.x += 2
r.y -= 3
print(p.y, q.x, r.y, s.x, t.y, u.x)
""", "2 13 19 31 42 51\n")
        self.output(self.pair + "scalar scalar = Point(3, 4)\nprint(scalar.x)", "3\n")
        self.output("scalar(int n) { return n }\nprint(scalar(42))", "42\n")
        self.output("scalar = 1\nprint(scalar)", "1\n")

    def test_rejected_nonrecords_and_rebinding(self):
        for value in ["1", '"text"', "[1, 2]", "float4(1,2,3,4)", "Empty()"]:
            with self.subTest(value=value):
                self.reject("struct Empty {}\nscalar x = " + value, "nonempty record or tuple")
        for source, problem in [("p = Point(1, 2)\nscalar p = Point(2, 1)", "requires a new local"),
                                ("scalar _ = Point(1, 2)", "requires one named variable"),
                                ("scalar p, q = Point(1, 2), 2", "requires one named variable"),
                                ("scalar p += 3", "expected '=' and an initializer")]:
            with self.subTest(source=source):
                self.reject(self.pair + source, problem)

    def test_small_abi_copy_and_large_borrow(self):
        self.output("""struct Edge { int64 x; int y }
read(Edge e) { return e.y }
scalar x = Edge(1, 2)
print(read(x))
""", "2\n")
        source = """struct Large { int64 a; int64 b; int64 c }
read(Large obj) { return obj.b }
scalar x = Large(1, 2, 3)
print(read(x))
"""
        self.source(source)
        for target in [1, 2, 3, 4]:
            result = self.command("build", f"--target=v{target}", status=1)
            self.assertIn(f"Large (24 bytes on x86-64-v{target})".encode(), result.stderr)
            self.assertIn(b"takes the address of scalar local 'x'", result.stderr)
        self.output(source.replace("read(x)", "read(copy(x))"), "2\n")
        self.output(source.replace("Large obj", "copy Large obj"), "2\n")

    def test_nested_borrow_but_return_by_value(self):
        prefix = """struct Inner { int64 x; int64 y; int64 z }
struct Outer { int i; Inner part }
"""
        self.reject(prefix + """
read(Inner p) { return p.x }
scalar a = Outer(1, Inner(2, 3, 4))
print(read(a.part))
""", "takes the address of scalar local 'a'")
        self.output(prefix + """
make() {
    scalar a = Outer(1, Inner(2, 3, 4))
    return a.part
}
q = make()
print(q.x, q.y, q.z)
""", "2 3 4\n")
        self.assertEqual(self.assembly().count("mov qword [r13"), 3)

    def test_receiver_and_dynamic_pointer(self):
        prefix = "dyn class A { int x; f() { return x } }\n"
        for source in ["dyn A r = a\nprint(r.f())", "read(dyn A v){return v.f()}\nprint(read(a))",
                       "print(a.f())", "dyn A r = a"]:
            with self.subTest(source=source):
                self.reject(prefix + "scalar a = A(2)\n" + source, "takes the address of scalar local 'a'")
        self.reject("""class Base { int i }
class Child extends Base { int j }
read(Base v) { return v.i }
scalar a = Base(3)
print(read(a))
""", "passing Base (4 bytes on x86-64-v3) by reference")
        self.output(prefix + "scalar a = A(2)\nprint(copy(a).f())", "2\n")

    def test_large_assignment_obeys_move_rules(self):
        source = """struct Large { int64 a; int64 b; int64 c }
scalar p = Large(1, 2, 3)
q = p
q.a += 1
print(p.a, q.a)
"""
        self.reject(source, "use of moved value 'p'")
        self.output(source.replace("q = p", "q = copy(p)"), "1 2\n")

    def test_saved_result_register_and_wide_fields(self):
        source = """struct Many {
    int8 x; uint32 y; int64 z; bool ok; float f; double d; uint64 big; uint16 k
}
make(int i) {
    saved2 int t = i + 2
    scalar p = Many(-1, 42, -9223372036854775807, true, 1.5, -0.25, 18446744073709551615, 65535)
    p.y += (uint32)t
    return p
}
q = make(12)
print(q.x, q.y, q.z, q.ok, q.f, q.d, q.big, q.k)
"""
        expected = "-1 56 -9223372036854775807 true 1.5 -0.25 18446744073709551615 65535\n"
        self.output(source, expected)
        code = self.assembly()
        self.assertIn("mov qword [rdx+0xe0]", code)
        self.assertNotIn("<rt_result>", code)
        self.output(source.replace("scalar ", ""), expected)
        code = self.assembly()
        self.assertIn("mov qword [rdx+rcx]", code)
        self.assertNotIn("<rt_result>", code)

    def test_tuple_conditional_results_and_inline(self):
        source = """make(int x, int y) {
    scalar p = (lo=x, hi=y)
    if x < 0 { return none }
    p.hi -= p.lo
    return p
}
print(make(2, 6) ?? (lo=0, hi=0), make(-1, 2) ?? (lo=0, hi=0))
"""
        for qualifier in ["", "inline "]:
            self.output(qualifier + source, "(lo=2, hi=4) (lo=0, hi=0)\n")

    def test_tail_reentry(self):
        self.output(self.pair + """
down(int n) {
    scalar p = Point(n, n + 1)
    if n <= 0 { return p }
    become down(n - 1)
}
q = down(100000)
print(q.x, q.y)
""", "0 1\n")
        self.assertNotIn("<rt_result>", self.assembly("down"))

    def test_primitive_results_above_register_count(self):
        random_source = random.Random(92451)
        for count in [1, 2, 4, 5, 9, 17, 35, 62]:
            fields = "; ".join(f"int64 n{k}" for k in range(count))
            terms = [random_source.randrange(-100000, 100000) for _ in range(count)]
            values = ", ".join(f"step + ({n})" for n in terms)
            total = " + ".join(f"p.n{k} * {k + 1}" for k in range(count))
            expected = sum((n + 32) * (k + 1) for k, n in enumerate(terms))
            for annotation in ["", "scalar "]:
                with self.subTest(count=count, annotation=annotation):
                    self.output(f"""struct R {{ {fields} }}
make(int64 step) {{
    {annotation}r = R({values})
    return r
}}
p = make(32)
print({total})
""", f"{expected}\n")
                    code = self.assembly()
                    self.assertNotIn("<rt_result>", code)
                    if annotation:
                        self.assertEqual(code.count("mov qword [r13"), count)
                    elif count > 4:
                        self.assertIn("mov r13, r11", code)
                        if count >= 9:
                            self.assertRegex(code, r"mov qword \[rsi\+rcx(?:\+0x[0-9a-f]+)?\], rax")

    def test_vector_members_and_arrays(self):
        for annotation in ["", "scalar "]:
            self.output(f"""struct P {{ float4 v; int k }}
make(int n) {{
    {annotation}p = P(float4(1, 2, 3, 4), n)
    p.v = p.v + p.v
    return p
}}
p = make(5)
print(p.v.sum(), p.k)
""", "20.0 5\n")
            self.output(f"""struct I {{ int values[3]; int x }}
make(int v) {{
    {annotation}p = I([v, v + 1, v + 2], 7)
    p.values[1] += p.x
    return p
}}
q = make(10)
print(q.values, q.x)
""", "[10, 18, 12] 7\n")
            self.assertIn("<rt_result>", self.assembly())

    def test_owned_fields_and_record_lists(self):
        source = """dataclass Cell { list(int) xs; str name; int index }
make(int i) {
    scalar c = Cell([i], "node" + str(i), i)
    c.xs.append(i + 1)
    return c
}
work() heap(4096) {
    xs = [make(-1)]
    int64 total = 0
    for i in 1..10000 {
        scalar v = make(i)
        xs[0] = v
        v.xs.append(-1)
        total += xs[0].xs[1]
    }
    print(xs, total)
}
work()
"""
        self.output(source, "[Cell(xs=[10000, 10001], name=node10000, index=10000)] 50015000\n")
        self.assertIn("<rt_result>", self.assembly())
        self.assertNotIn(b"return scalar fields directly", self.command("lower").stdout)

    def test_row_stores_snapshot_independent_fields(self):
        for layout in ["aos", "soa", "aosoa(4)"]:
            self.output(f"""dataclass Pair {{ int x; int y }}
{layout} a = [Pair(1, 2)]
scalar p = Pair(3, 4)
a.append(p)
p.x += 10
a[0] = p
print(a)
""", "[Pair(x=13, y=4), Pair(x=3, y=4)]\n")

    def test_generic_application_layout(self):
        self.output("""generic T
dataclass Box { T value }
make(x) { scalar b = Box(x); return b }
print(make(15), make("name"), make([1, 2]))
""", "Box(value=15) Box(value=name) Box(value=[1, 2])\n")
        report = self.command("lower").stdout
        self.assertEqual(report.count(b"return scalar fields directly"), 1)

    def test_invariant_and_overflow_preserved(self):
        self.fails("""struct Point { int x; int y; invariant x < y }
make(int n) { scalar p = Point(1, 2); p.x = n; return p }
print(make(3).x)
""", "InvariantFailed")
        self.fails(self.make.replace("make(4, 3)", "make(2147483647, 1)"), "IntegerOverflow")
