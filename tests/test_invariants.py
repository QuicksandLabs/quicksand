from support import CompilerCase


class RecordInvariants(CompilerCase):
    span = """
struct Span {
    int start
    int end
    invariant start <= end
}
"""

    def test_literal_violations_are_compile_errors(self):
        for predicate in ["start <= end", "this.start <= this.end", "0 <= start && start <= end"]:
            with self.subTest(predicate=predicate):
                source = self.span.replace("start <= end", predicate)
                self.reject(source + "print(Span(4, 2))", "constant construction violates the invariant")

    def test_runtime_violation_is_typed(self):
        self.output(self.span + """
build(int start, int end) { return Span(start, end) }
change(int n) { r = Span(0, 1); r.start = n; return r }
match build(4, 2) { ok(_) => assert false panic(InvariantFailed e) => print(e) }
match change(5) { ok(_) => assert false panic(InvariantFailed e) => print(e) }
print(build(3, 3), change(1))
""", "InvariantFailed\nInvariantFailed\nSpan(start=3, end=3) Span(start=1, end=1)\n")

    def test_tuple_write_is_one_boundary(self):
        self.output(self.span + """
r = Span(1, 5)
r.end = 9
r.start, r.end = 10, 20
print(r, sizeof(Span))
""", "Span(start=10, end=20) 8\n")
        self.fails(self.span + "r = Span(1, 5)\nr.start = 10\nr.end = 20", "InvariantFailed")
        self.fails(self.span + "r = Span(1, 5)\nr.start, r.end = 20, 10", "InvariantFailed")

    def test_nested_tuple_writes_and_overlap(self):
        source = self.span + """
class Outer { Span s; int limit; invariant s.end <= limit }
o = Outer(Span(1, 5), 10)
"""
        self.output(source + "o.s.start, o.s.end, o.limit = 10, 20, 30\nprint(o)",
                    "Outer(s=Span(start=10, end=20), limit=30)\n")
        self.fails(source + "o.s.start = 6", "InvariantFailed")
        self.fails(source + "o.s.end = 11", "InvariantFailed")
        self.reject(source + "o.s.end, o.s.end = 2, 3", "overlapping tuple assignment")
        self.reject(source + "o.s, o.s.end = Span(8, 9), 10", "overlapping tuple assignment")

    def test_method_interior_and_observable_exit(self):
        source = """
class Span {
    int start
    int end
    invariant start <= end
    set shift(int n) { this.start += n; this.end += n }
    set invalid(int n) { start += n; return }
    set observed(int n) { start += n; print(this); end += n }
}
r = Span(0, 1)
"""
        self.output(source + "r.shift = 7\nprint(r)", "Span(start=7, end=8)\n")
        self.fails(source + "r.invalid = 7", "InvariantFailed")
        self.source(source + "r.observed = 7")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"InvariantFailed", result.stderr)

    def test_custom_constructor_and_failure(self):
        source = """
class Span {
    int start
    int end
    invariant start <= end
    Span(int a, int b) { start = a; end = b }
}
"""
        self.output(source + "print(Span(1, 5))", "Span(start=1, end=5)\n")
        self.fails(source + "print(Span(5, 1))", "InvariantFailed")

    def test_inheritance_preserves_every_constraint(self):
        source = """
class Range {
    int start
    int end
    invariant start <= end
    set shift(int n) { start += n; end += n }
    operator +=(int n) { start += n; end += n }
    set operator [](int k, int n) { end = k + n }
}
class Limited extends Range { int limit; invariant end <= limit }
"""
        self.reject(source + "print(Limited(4, 1, 5))", "violates the invariant")
        self.reject(source + "print(Limited(1, 4, 2))", "violates the invariant")
        for mutation in ["r.shift = 7", "r += 7", "r[0] = 8"]:
            with self.subTest(mutation=mutation):
                self.fails(source + "r = Limited(0, 1, 5)\n" + mutation, "InvariantFailed")

    def test_nested_property_setter_checks_outer(self):
        source = """
class Item { int x; set value(int n) { x = n } }
struct Container { Item item; int limit; invariant item.x <= limit }
c = Container(Item(1), 2)
"""
        self.output(source + "c.item.value = 2\nprint(c)", "Container(item=Item(x=2), limit=2)\n")
        self.fails(source + "c.item.value = 3", "InvariantFailed")

    def test_collection_writes_and_multiple_invariants(self):
        source = """
dataclass Ring {
    list(int) items
    int head
    int count
    invariant 0 <= count && count <= items.len()
    invariant head == 0 || head < items.len()
    invariant count == 0 || items[head] > 0
}
"""
        self.output(source + "r = Ring([1, 2], 0, 2)\nr.items[0] = 4\nprint(r)",
                    "Ring(items=[4, 2], head=0, count=2)\n")
        self.fails(source + "r = Ring([1, 2], 0, 2)\nr.items[0] = 0", "InvariantFailed")
        self.fails(source + "print(Ring([1, 2], 2, 2))", "InvariantFailed")
        self.fails(source + "print(Ring([1, 2], 0, 3))", "InvariantFailed")

    def test_unused_declarations_are_checked(self):
        for predicate, message in [
            ("missing > 0", "undefined name 'missing'"),
            ("rand() > 0", "contract requires a pure expression"),
            ("x + 1", "condition requires bool"),
        ]:
            with self.subTest(predicate=predicate):
                self.reject("class A { int x; invariant " + predicate + " }\nprint(2)", message)

    def test_builtin_spelling_cannot_mask_a_constructor_effect(self):
        source = 'class sqrt { int x; sqrt() { print("unexpected"); x = 1 } }\n'
        for declaration in [
            "class A { int x; invariant sqrt().x > 0 }",
            "class A { int x; prove invariant sqrt().x > 0 }",
            "f(int n) requires sqrt().x > 0 { return n }",
        ]:
            with self.subTest(declaration=declaration):
                self.reject(source + declaration + "\nprint(2)", "contract requires a pure expression")

    def test_proof_only_construction_and_mutation(self):
        source = "struct A { int x; prove invariant x >= 0 }\n"
        self.output(source + "a = A(3)\na.x = 4\nprint(a)", "A(x=4)\n")
        self.reject(source + "a = A(3)\na.x = -1", "proof-only clause is false")
        self.reject(source + "a = A(-1)", "proof-only clause is false")
        self.output(source + """
make(int n) { if n < 0 { return A(0) }; return A(n) }
print(make(-1), make(2))
""", "A(x=0) A(x=2)\n")
        self.reject(source + "print(A(int.parse(read_line(stdin))))", "proof-only clause")

    def test_edited_imports_cannot_reuse_stale_checks(self):
        module = self.work / "span.q"
        module.write_text(self.span)
        self.source('#from "span.q" import Span\nprint(Span(2, 2))')
        self.assertEqual(self.command("run", "-j4").stdout, b"Span(start=2, end=2)\n")
        module.write_text(self.span.replace("<=", "<"))
        for flags in [("-j4",), ("--no-cache", "-j1")]:
            with self.subTest(flags=flags):
                result = self.command("check", *flags, status=1)
                self.assertIn(b"violates the invariant", result.stderr)
        module.write_text(self.span)
        self.assertEqual(self.command("run", "-j1").stdout, b"Span(start=2, end=2)\n")
