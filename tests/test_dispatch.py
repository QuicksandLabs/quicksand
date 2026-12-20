from support import CompilerCase


class Dispatch(CompilerCase):
    carriers = """
dyn class Carrier {
    postage(int grams) { return grams }
    str name() { return "standard" }
}
dataclass Bike extends Carrier {
    int fee
    postage(int grams) { return this.fee }
    str name() { return "bike" }
}
dataclass Air extends Carrier {
    int rate
    str company
    postage(int grams) { return grams * this.rate }
    str name() { return this.company }
}
dataclass Express extends Air {
    int fee
    postage(int grams) { return grams * this.rate + this.fee }
}
quote(dyn Carrier carrier, int grams) { return carrier.postage(grams) + 25 }
"""

    def test_c05(self):
        self.output(self.carriers + """
static_quote(Carrier carrier, int grams) { return carrier.postage(grams) + 25 }
specialize(carrier, int grams) { return carrier.postage(grams) + 25 }
bike = Bike(100)
air = Air(3, "air")
print(quote(bike, 40), quote(air, 40))
print(static_quote(bike, 40), static_quote(air, 40))
print(specialize(bike, 40), specialize(air, 40))
Carrier base = air
print(quote(base, 40))
""", "125 145\n65 65\n125 145\n65\n")
        lowered = self.command("lower").stdout
        self.assertEqual(lowered.count(b" quote("), 1)
        self.assertEqual(lowered.count(b" static_quote("), 1)
        self.assertEqual(lowered.count(b" specialize("), 2)
        self.assertIn(b"dyn Carrier carrier", lowered)
        self.assertIn(b"dyn Carrier.postage ->", lowered)
        self.assertIn(b"Air.postage", lowered)
        self.assertIn(b"Bike.postage", lowered)

    def test_multilevel_and_forwarding(self):
        self.output(self.carriers + """
relay(dyn Carrier item) { return item.name(), quote(item, 40) }
duo(dyn Carrier a, dyn Carrier b) { return relay(a), relay(b) }
print(duo(Express(5, "ex" + "press", 5), Bike(1)))
print(duo(Air(4, "air"), Carrier()))
""", "((express, 230), (bike, 26))\n((air, 185), (standard, 65))\n")

    def test_borrowed_storage(self):
        self.output("""
dyn class Source { get() { return "none" } }
dataclass Row extends Source {
    list(str) data
    int index
    get() { return this.data[this.index] }
}
read(dyn Source source) { return source.get() }
run() heap(4096) {
    for i in 1..10000 {
        s = read(Row(["other", "n=" + str(i)], 1))
        assert s == "n=" + str(i)
        match read(Row([s], 1)) {
            ok(_) => assert false
            panic(OutOfBounds _) => continue
        }
    }
}
run()
""", "")

    def test_view_escape_and_invalid_use(self):
        self.reject(self.carriers + "leak(dyn Carrier c) { return c }", "dynamic borrow cannot escape")
        self.reject(self.carriers + "leak(dyn Carrier c) { return (1, c) }", "dynamic borrow cannot escape")
        self.reject(self.carriers + "read(dyn Carrier c) { return c.fee }", "dynamic borrow cannot escape")
        self.reject(self.carriers + "print(quote(123, 1))", "cannot borrow")
        self.reject("class A {}\nf(dyn A a) {}", "expected a dyn class")
        self.reject(self.carriers + "f(dyn Carrier c) { c.missing() }", "private dynamic method")

    def test_override_contract(self):
        base = "dyn class A { int run(int n) { return n } }\ndataclass B extends A { "
        for method, reason in [
            ("int run() { return 0 }", "parameter count"),
            ("int run(str n) { return 0 }", "must match parameter"),
            ("int run(int k) { return k }", "must match parameter"),
            ("str run(int n) { return \"x\" }", "result does not match"),
            ("int panic run(int n) { return n + 1 }", "widens declared")
        ]:
            self.reject(base + method + " }", reason)
        self.reject(base + "run(int n) { return n * 2 } }\nf(dyn A a) { return a.run(4) }",
                    "undeclared outcome")
        self.reject("dyn class A { run(n) { return n } }\nf(dyn A a) { return a.run(1) }",
                    "dynamic methods require typed arguments")

    def test_default_arguments_and_failure(self):
        self.output("""
dyn class Reader { read(int pos = 1) { return pos } }
class Local extends Reader {
    read(int pos = 3) { if pos < 0 { return err("invalid") }; return pos }
}
default_read(dyn Reader r) { return r.read() }
checked(dyn Reader r, int pos) { return match r.read(pos) { ok(n) => n err(_) => -1 } }
print(Local().read(), default_read(Local()), checked(Local(), -5), checked(Reader(), -5))
""", "3 1 -1 -5\n")

    def test_layout_and_cycles(self):
        self.output("""
class A { int x; int y }
class B extends A { int z }
as_base(A a) { return a }
select(bool testit) { return A(1, 2) if testit else B(3, 4, 5) }
print(as_base(B(2, 3, 4)), select(false), sizeof(B))
""", "A(x=2, y=3) A(x=3, y=4) 12\n")
        self.reject("class A extends B {}\nclass B extends A {}", "cyclic inheritance")
        self.reject("class A extends Missing {}", "unknown base class")
        self.reject("class A { int x }\nclass B extends A { int x }", "duplicate inherited")
        self.reject("union U { V() }\nclass A extends U {}", "cannot extend a tagged union")

    def test_imported_contract(self):
        (self.work / "base.q").write_text("""
dyn class Base {
    int price() { return 1 }
}
int read(dyn Base b) { return b.price() }
""")
        self.output("""
#from "base.q" import Base, read
class Different extends Base {
    int x
    int price() { return this.x }
}
print(read(Different(42)))
""", "42\n")
