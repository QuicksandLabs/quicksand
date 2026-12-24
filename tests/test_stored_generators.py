from support import CompilerCase


class StoredGenerators(CompilerCase):
    def test_range_generators_remember_their_own_position(self):
        source = """
scan() heap(0, static) {
    let a = (n for n in -1..1)
    let b = (n for n in 10..11)
    for k in 1..4 {
        print(a.next() ?? -99, b.next() ?? -98)
    }
}
scan()
"""
        expected = "-1 10\n0 11\n1 -98\n-99 -98\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_range_generator_exhaustion_and_integer_boundaries(self):
        self.output("""
empty = (n for n in 3..2)
match empty.next() { ok(v) => print(v) none => print("empty") }
max = (n for n in 9223372036854775806..9223372036854775807)
print(max.next())
print(max.next())
match max.next() { none => print("done") }
print(max.next() ?? 0)
""", "empty\n9223372036854775806\n9223372036854775807\ndone\n0\n")

    def test_stored_generator_cannot_be_copied_replaced_or_captured(self):
        prefix = "g = (n for n in 1..2)\n"
        for extra, message in [
            ("h = g", "cannot escape its binding"),
            ("g = (n for n in 5..6)", "cannot be replaced"),
            ("read = () { return g.next() }\nprint(read())", "cannot be captured"),
            ("print(g.next(1))", "only supports .next() without arguments"),
            ("print(g.len())", "only supports .next() without arguments"),
        ]:
            with self.subTest(extra=extra):
                self.reject(prefix + extra, message)
        self.reject("xs = [[1], [2]]\n" "g = (x for x in xs)", "an integer range, a named list or another stored generator")
        self.reject("g = (x for x in [1, 2])", "an integer range, a named list or another stored generator")


    def test_stored_range_computation_and_filter_are_lazy(self):
        source = """
g = (n * n for n in 1..6 if 1 < n < 6 && n % 2 == 0)
h = (n < 0 for n in -1..0)
print(g.next() ?? -1, h.next() ?? false)
print(g.next() ?? -1, h.next() ?? true)
print(g.next() ?? -1, h.next() ?? true)
print(g.next() ?? -1)
"""
        expected = "4 true\n16 false\n-1 true\n-1\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_stored_range_panic_stops_pulling(self):
        self.output("""
g = (10 / (n - 2) for n in 1..3)
print("created")
print(g.next())
match g.next() { panic(e) => print(e) }
match g.next() { none => print("done") }
h = (10 / (n - 2) for n in 1..3 if n != 2)
print(h.next(), h.next())
""", "created\n-10.0\nDivisionByZero\ndone\n-10.0 10.0\n")
        self.reject("factor = 2\ng = (n * factor for n in 1..3)\nfactor = 3", "cannot change 'factor' after a stored generator captured it")
        self.reject("xs = [1]\ng = (n + xs.len() for n in 1..3)", "capturing a name other than a number, bool or string variable")
        self.reject("xs = [1]\ng = (n + xs[0] for n in 1..3)", "a value other than numbers, bools, strings")
        self.reject("g = (n for n in 1..3 if n)", "condition requires bool")


    def test_captures_and_computed_bounds(self):
        self.output("""
scale(int k, int n) {
    g = (x * k for x in 1..n if x % 2 == 1)
    print(g.next(), g.next())
    for rest in g { print("rest", rest) }
}
scale(10, 7)
base = 100
flag = true
h = (base + y if flag else 0 for y in 0..base - 99)
print(h.next(), h.next(), h.next() ?? -1)
""", "10 30\nrest 50\nrest 70\n100 101 -1\n")

    def test_forward_and_reverse_cursors_keep_independent_captures(self):
        self.output("""
scan(list(int) xs, int k, bool enabled) {
    g = (x + k + k for x in xs if enabled && x < k)
    r = xs.reverse_iter()
    h = (n + k for n in 1..2)
    print(g.next() ?? -1, r.next() ?? -1, h.next() ?? -1)
    print(g.next() ?? -1, r.next() ?? -1, h.next() ?? -1)
    print(g.next() ?? -1, r.next() ?? -1, h.next() ?? -1)
}
scan([1,6,2],5,true)
""", "11 2 6\n12 6 7\n-1 1 -1\n")

    def test_named_scalar_lists(self):
        self.output("""
scan(list(int) xs, int k) {
    g = (x * k for x in xs if x > 0)
    print(g.next() ?? -1)
    for rest in g { print("rest", rest) }
    print(g.next() ?? -1)
}
scan([3, -1, 4, 5], 10)
scan([], 2)
ws = [1.5, 2.5]
h = (w * 2.0 for w in ws)
print(h.next(), h.next(), h.next() ?? 0.0)
""", "30\nrest 40\nrest 50\n-1\n-1\n-1\n3.0 5.0 0.0\n")
        self.reject("xs = [1, 2]\ng = (x for x in xs)\nxs.append(3)", "cannot change 'xs' after a stored generator captured it")
        self.reject("xs = [1, 2]\ng = (x for x in xs)\nxs[0] = 3", "cannot change 'xs' after a stored generator captured it")
        self.reject("xs = [1, 2]\ng = (x for x in xs)\nys = xs\nys[0] = 7\nprint(g.next() ?? 0)", "use of moved value 'xs'")

    def test_tuple_and_record_yields(self):
        self.output("""
dataclass Pt { int x; int y }

grid(int w, int k) heap(0, static) {
    cells = (((i, i * k), Pt(i, -i)) for i in 0..w if i != 1)
    match cells.next() { ok(c) => print(c.0.1, c.1.y) none => print("none") }
    for pair, pt in cells { print(pair.0 + pair.1, pt.x * pt.y) }
}

grid(3, 10)
flags = ((i, i % 2 == 0) for i in 1..2)
print(flags.next() ?? (0, false), flags.next() ?? (0, false), flags.next() ?? (-1, false))
""", "0 0\n22 -4\n33 -9\n(1, false) (2, true) (-1, false)\n")
        self.reject("g = (i for i in 1..2)\nfor a, b in g { print(a) }", "multiple loop variables require a generator of tuples")
        self.reject("g = ((i, i) for i in 1..2)\nfor a, b, c in g { print(a) }", "expected 2 loop variables for this tuple")
        self.reject("g = ((x = i, y = i) for i in 1..2)\nprint(g.next() ?? (x = 0, y = 0))", "plain records or tuples of them")

    def test_string_yields(self):
        self.output("""
dataclass Tag { str name; int n }

labels(int n) {
    let names = ("item " + str(i) for i in 1..n)
    print(names.next() ?? "none")
    for name in names { print(name.upper()) }
    let tags = (Tag("t" + str(i), i) for i in 1..2)
    for tag in tags { print(tag.name, tag.n) }
    let pairs = ((str(i), i * i) for i in 1..2)
    for text, square in pairs { print(text + "=" + str(square)) }
}

labels(3)
""", "item 1\nITEM 2\nITEM 3\nt1 1\nt2 2\n1=1\n2=4\n")

    def test_string_captures_and_interpolation(self):
        self.output("""
label(str prefix, int n) {
    let names = (f"{prefix}-{i}" for i in 1..n if prefix != "")
    for name in names { print(name) }
    let unit = " kg"
    let weights = (str(i * 5) + unit for i in 1..2)
    print(weights.next() ?? "", weights.next() ?? "", weights.next() ?? "end")
}

label("box", 3)
label("", 3)
""", "box-1\nbox-2\nbox-3\n5 kg 10 kg end\n5 kg 10 kg end\n")
        self.reject("f() {\n    mut s = \"a\"\n    let g = (s + str(i) for i in 1..2)\n    s = \"b\"\n    print(g.next() ?? \"\")\n}\nf()",
                    "cannot change 's' after a stored generator captured it")

    def test_generators_chain(self):
        self.output("""
pipeline(int n) {
    let squares = (x * x for x in 1..n)
    let odd = (q for q in squares if q % 2 == 1)
    let labels = ("sq " + str(v) for v in odd)
    print(labels.next() ?? "none")
    for l in labels { print(l) }
    print(squares.next() ?? -1, odd.next() ?? -1)
    let a = (i for i in 1..4)
    let b = (j * 10 for j in a)
    print(a.next() ?? 0, b.next() ?? 0, a.next() ?? 0, b.next() ?? 0)
}

pipeline(5)
let src = (10 / (n - 2) for n in 1..3)
let doubled = (v * 2 for v in src)
print(doubled.next())
match doubled.next() { panic(e) => print(e) }
match doubled.next() { none => print("done") }
""", "sq 1\nsq 9\nsq 25\n-1 -1\n1 20 3 40\n-20.0\nDivisionByZero\ndone\n")
        self.reject("let a = (i for i in 1..3)\nlet b = (j for j in a)\nfor x in a { print(b.next() ?? 0) }",
                    "a stored generator is already borrowed for iteration")

    def test_lists_of_strings_records_and_tuples(self):
        self.output("""
dataclass Item { str name; int qty }

report(list(str) names, list(Item) items, list((str, int)) pairs) {
    let shout = (n.upper() + "!" for n in names if n != "")
    for s in shout { print(s) }
    let low = (it.name for it in items if it.qty < 5)
    print(low.next() ?? "none", low.next() ?? "none", low.next() ?? "none")
    let totals = (name + "=" + str(n * 2) for name, n in pairs)
    for t in totals { print(t) }
}

report(["a", "", "bc"], [Item("x", 3), Item("y", 9), Item("z", 1)], [("p", 1), ("q", 2)])
""", "A!\nBC!\nx z none\np=2\nq=4\n")
        self.reject("xs = [1, 2]\ng = (a for a, b in xs)", "multiple generator variables require a source of tuples")
        self.reject("xs = [(1, 2)]\ng = (a for a, b, c in xs)", "expected 2 generator variables for this tuple")
        self.reject("xs = [\"a\"]\ng = (x for x in xs)\nxs.append(\"b\")", "cannot change 'xs' after a stored generator captured it")

    def test_dictionaries_and_sets(self):
        self.output("""
stock(dict(str, int) d, set(str) tags) {
    let low = (name for name, n in d.items() if n < 3)
    for x in low { print("low", x) }
    let names = (k.upper() for k in d)
    print(names.next() ?? "", names.next() ?? "", names.next() ?? "", names.next() ?? "end")
    let doubled = (v * 2 for v in d.values())
    for v in doubled { print(v) }
    let shown = ("#" + t for t in tags)
    for t in shown { print(t) }
    let pairs = ((k, v) for k, v in d.items())
    print(pairs.next() ?? ("", 0))
}

stock({"tea": 1, "rice": 5, "salt": 0}, {"a", "b"})
""", "low tea\nlow salt\nTEA RICE SALT end\n2\n10\n0\n#a\n#b\n(tea, 1)\n")
        self.reject("mut d = {\"a\": 1}\nlet g = (k for k in d)\nd[\"b\"] = 2", "cannot change 'd' after a stored generator captured it")
        self.reject("mut d = {\"a\": [1]}\nlet g = (v for v in d.values())", "keys or values are not numbers, bools or strings")
        self.reject("let d = {\"a\": 1}\nlet g = (k for k in d.items())", "dictionary items() requires a key and a value binding")

    def test_several_for_clauses(self):
        self.output("""
dataclass P { str name; int age }

pairs(int n, list(str) names) heap(0, static) {
    let g = ((x, y) for x in 1..n for y in x..n if x + y != 4)
    print(g.next() ?? (0, 0))
    for p in g { print(p) }
    let trip = (a * 100 + b * 10 + c for a in 1..2 if a != 3 for b in 0..a for c in b..1)
    for t in trip { print(t) }
    let e = (a * b for a in 1..0 for b in 1..3)
    print(e.next() ?? -1)
}

labels(list(P) people, int k) {
    let g = (p.name + ":" + str(i) for p in people if p.age > 18 for i in 1..k)
    for x in g { print(x) }
    let d = (10 / (i - j) for i in 2..3 for j in 1..2)
    print(d.next() ?? 0)
    match d.next() { panic(e) => print(e) ok(v) => print("ok", v) none => print("none") }
    match d.next() { panic(e) => print(e) ok(v) => print("ok", v) none => print("none") }
}

pairs(3, ["a", "b"])
labels([P("ann", 30), P("bo", 9), P("cy", 40)], 2)
""", "(1, 1)\n(1, 2)\n(2, 3)\n(3, 3)\n100\n101\n111\n200\n201\n211\n-1\n"
     "ann:1\nann:2\ncy:1\ncy:2\n10.0\nDivisionByZero\nnone\n")
        self.reject("let g = (x for x in 1..2 for x in 1..2)", "duplicate generator variable 'x'")
        self.reject("let xs = [(1, 2)]\nlet g = (a for a, b in xs for c in 1..2)", "destructuring in a stored generator with several for clauses")

    def test_for_continues_from_the_stored_cursor(self):
        source = """
scan() heap(0, static) {
    g = (n * 2 for n in 1..6 if n % 2 == 0)
    seen = 0
    print(g.next() ?? -1)
    for v in g bound(1) invariant seen <= 1 {
        seen++
        v += 1
        print(v)
        break
    }
    for v in g { print(v); continue }
    for v in g { print("never", v) }
    print(g.next() ?? -1)
}
scan()
"""
        expected = "4\n9\n12\n-1\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_for_stored_generator_preserves_failure_and_exclusive_use(self):
        self.output("""
scan() {
    g = (10 / (n - 2) for n in 1..3)
    for v in g { print(v) }
}
match scan() { panic(e) => print(e) }
""", "-10.0\nDivisionByZero\n")
        self.output("""
g = (n for n in 1..3)
for _ in g { break }
print(g.next() ?? -1)
""", "2\n")
        prefix = "g = (n for n in 1..3)\n"
        self.reject(prefix + "for v in g { print(g.next() ?? 0) }", "already borrowed for iteration")
        self.reject(prefix + "for v in g { for k in g { print(k) } }", "already borrowed for iteration")
        self.reject(prefix + "unroll(2) for v in g { print(v) }", "optimization directives")
        self.fails(prefix + "for v in g bound(1) { print(v) }", "LoopBoundExceeded")
