from test_outcome_text import OutcomeCase


class OutcomeDispatch(OutcomeCase):
    types = """struct Bad { int code; str why }
struct Worse { int level }
"""

    def test_dynamic_methods_share_one_failure_row(self):
        self.source(self.types + """dyn class Carrier {
    int err panic cost(int grams) { return grams }
}
class Bike extends Carrier {
    int err panic cost(int grams) {
        if grams > 5 { err(Bad(grams, "bike" + str(grams))) }
        return grams * 2
    }
}
class Air extends Carrier {
    int err panic cost(int grams) {
        if grams > 3 { err(Worse(grams)) }
        if grams == 2 { panic(Bad(grams, "air" + str(grams))) }
        return grams * 10
    }
}
quote(dyn Carrier c, int grams) { return c.cost(grams) }
show(dyn Carrier c, int grams) {
    match quote(c, grams) {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.code, b.why)
        err(Worse w) => print("worse", w.level)
        err(e) => print("err", e)
        panic(Bad b) => print("panic bad", b.code, b.why)
        panic(p) => print("panic", p)
    }
}
n = read_int(stdin)
bike = Bike()
air = Air()
base = Carrier()
for i in 0..1 {
    show(bike, n + i)
    show(air, n + i)
    show(base, n + i)
}
match air.cost(n) {
    ok(v) => print("direct", v)
    err(Worse w) => print("direct worse", w.level)
    panic(Bad b) => print("direct panic", b.why)
    err(e) => print(e)
    panic(p) => print(p)
}
""")
        self.outputs({
            1: "ok 2\nok 10\nok 1\nok 4\npanic bad 2 air2\nok 2\ndirect 10\n",
            2: "ok 4\npanic bad 2 air2\nok 2\nok 6\nok 30\nok 3\ndirect panic air2\n",
            7: "bad 7 bike7\nworse 7\nok 7\nbad 8 bike8\nworse 8\nok 8\ndirect worse 7\n",
        })
        self.identical_builds()

    def test_function_values_keep_their_own_types(self):
        self.source(self.types + """first(int n) {
    if n > 3 { err(Bad(n, "first" + str(n))) }
    return n
}
second(int n) {
    if n > 2 { err(Worse(n)) }
    return n * 100
}
third(int n) { return n + 1 }
int err panic both(fn(int) -> int err panic f, int n) { return f(n) + f(n + 1) }
n = read_int(stdin)
list(fn(int) -> int err panic) all = [first, second, third]
for f in all {
    match f(n) {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.code, b.why)
        err(Worse w) => print("worse", w.level)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
match both(first, n) {
    ok(v) => print("ok", v)
    err(Bad b) => print("bad", b.code, b.why)
    err(e) => print("err", e)
    panic(p) => print("panic", p)
}
seen = [n, 2]
fn(int) -> int err panic f = (int k) {
    if k > seen.len() { err(Worse(seen[0])) }
    return k
}
match f(n) {
    ok(v) => print("ok", v)
    err(Worse w) => print("worse", w.level)
    err(e) => print(e)
    panic(p) => print(p)
}
""")
        self.outputs({1: "ok 1\nok 100\nok 2\nok 3\nok 1\n",
                      3: "ok 3\nworse 3\nok 4\nbad 4 first4\nworse 3\n",
                      7: "bad 7 first7\nworse 7\nok 8\nbad 7 first7\nworse 7\n"})

    def test_interface_views(self):
        self.source(self.types + """interface Source { int err(Worse | Bad | OutOfMemory) panic read(int n) }
class File {
    int base
    int err(OutOfMemory | Bad) panic read(int n) {
        if n > 3 { err(Bad(n, "file" + str(base))) }
        return n + base
    }
}
class Net {
    int port
    int err(Bad | Worse | OutOfMemory) panic read(int n) {
        if n > 5 { err(Bad(n, "net" + str(port))) }
        if n == 5 { err(Worse(port)) }
        return n + port
    }
}
pull(dyn Source s, int n) { return s.read(n) }
show(dyn Source s, int n) {
    match pull(s, n) {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.code, b.why)
        err(Worse w) => print("worse", w.level)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
n = read_int(stdin)
show(File(10), n)
show(Net(80), n)
print(pull(File(10), n))
""")
        self.outputs({1: "ok 11\nok 81\n11\n"})
        result = self.command("run", stdin=b"5\n", status=1)
        self.assertEqual((result.stdout, result.stderr),
                         (b"bad 5 file10\nworse 80\n", b"err at line 7: Bad {code=5, why=file10}\n"))

    def test_contracts_limit_the_failure_types(self):
        other = "struct Bad { int code }\nstruct Other { int code }\n"
        fail = "{ if n > 3 { err(Other(n)) }\n return n }\n"
        self.reject(other + "dyn class Source { int err(Bad) read(int n) { return n } }\n"
                    "class File extends Source { int err read(int n) " + fail + " }\n"
                    "pull(dyn Source s, int n) { return s.read(n) }\nf = File()\nprint(pull(f, 1))\n",
                    "dynamic override can propagate an undeclared failure type")
        self.reject(other + "interface Source { int err(Bad) read(int n) }\n"
                    "class File { int base\n int err read(int n) " + fail + " }\n"
                    "pull(dyn Source s, int n) { return s.read(n) }\nf = File(1)\nprint(pull(f, 1))\n",
                    "dynamic override can propagate an undeclared failure type")
        self.reject(other + "int err once(fn(int) -> int err(Bad) f, int n) { return f(n) }\n"
                    "wrong(int n) " + fail + "print(once(wrong, 2))\n",
                    "'wrong' exceeds the failure types listed by fn(int) -> int err(Bad)")
        self.reject(other + "int err once(fn(int) -> int err(Bad | OutOfMemory) f, int n) { return f(n) }\n"
                    'wrong(int n) { if n > 3 { err("text") }\n return n }\nprint(once(wrong, 2))\n',
                    "'wrong' exceeds the failure types listed by fn(int) -> int err(Bad | OutOfMemory)")

    def test_reports_name_the_types(self):
        self.source(self.types + """check(int n) {
    if n > 3 { err(Bad(n, "x" + str(n))) }
    if n == 2 { err("two") }
    return n
}
only(int n) {
    if n > 3 { err(Worse(n)) }
    return n
}
n = read_int(stdin)
match only(n) { ok(v) => print(v) err(Worse w) => print(w.level) }
print(check(n))
""")
        explicit = self.command("explicit", "--level", "3", "main.q").stdout.decode()
        self.assertIn("effects(alloc) int err(OutOfMemory | str | Bad) check(int n) {", explicit)
        self.assertIn("pure int err(Worse) only(int n) {", explicit)
        self.assertIn("// @qs explicit 3 propagates err(Worse)\n    if n > 3", explicit)
        self.assertIn("// @qs explicit 3 handles err(Worse)\n// @qs explicit 3 propagates WriteFailed\n"
                      "match only(n)", explicit)
        self.command("doc", "main.q", "-o", "docs")
        pages = "".join(page.read_text() for page in (self.work / "docs").rglob("*.html"))
        self.assertIn("check(int n) -&gt; int err(OutOfMemory | str | Bad)", pages)
        self.assertIn("only(int n) -&gt; int err(Worse)", pages)
        proof = self.command("prove", "--show", "only").stdout.decode()
        self.assertIn("Worse  runtime", proof)
        rows = self.command("query", "--format", "csv", "select function, kind, handled from checks").stdout.decode()
        self.assertIn("check,Bad,false", rows)
        self.assertIn("only,Worse,false", rows)
        self.assertNotIn("only,str", rows)

    def test_build_diff_names_a_new_failure_type(self):
        source = self.types + """check(int n) {
    if n > 3 { err(Bad(n, "x")) }
    return n
}
n = read_int(stdin)
match check(n) { ok(v) => print(v) err(_) => print("failed") }
"""
        self.source(source)
        self.command("build")
        self.source(source.replace("    return n\n", "    if n == 2 { err(Worse(n)) }\n    return n\n"))
        self.command("build")
        report = self.command("build", "--diff=previous..last").stdout.decode()
        self.assertIn("instance main.q::check(int)  typed failures  err(Bad) -> err(Bad), err(Worse)", report)
        self.assertIn("instance main.q::check(int)  check err(Worse) #2  retained", report)
