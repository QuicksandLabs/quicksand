from support import CompilerCase


COUNTDOWN = """
countdown(int n) {
    mut i = n
    while (i > 0) {
        perform Yield(i)
        i -= 1
    }
}
"""


class GeneratorFunctions(CompilerCase):
    def test_early_return_keeps_the_callers_scopes(self):
        self.output("""
gen(int n) {
    perform Yield(1)
    if (n > 0) { return }
    perform Yield(2)
}
apply (budget = Fuel(1000)) {
    for x in gen(1) { print(x) }
    mut t = 0
    for i in 0..100 { t += i }
    print(t)
}
print("end")
""", "1\n5050\nend\n")

    def test_for_loop_handles_yield_from_a_named_function(self):
        self.output("""
evens(list(int) nums) {
    for x in nums { if (x % 2 == 0) { perform Yield(x) } }
}
for v in evens([1, 2, 3, 4, 6, 7]) { print(v) }
""", "2\n4\n6\n")

    def test_break_continue_and_return_leave_the_right_frame(self):
        self.output(COUNTDOWN + """
opening(int n) {
    for i in 0..n {
        if (i == 2) { return }
        perform Yield(i)
    }
}
int first_below(int n, int limit) {
    for x in countdown(n) { if (x < limit) { return x } }
    return -1
}
mut total = 0
for x in countdown(5) {
    if (x == 4) { continue }
    if (x == 1) { break }
    total += x
}
print(total)
for x in opening(10) { print(x) }
print(first_below(6, 3), first_below(2, 0))
""", "10\n0\n1\n2 -1\n")

    def test_several_yields_tuples_strings_and_nested_generators(self):
        self.output(COUNTDOWN + """
pairs(int n) {
    for i in 0..n { perform Yield((i, i * i)) }
}
words(str prefix) {
    let first = prefix + "-one"
    perform Yield(first)
    perform Yield(prefix + "-two")
}
doubled(int n) {
    for x in countdown(n) { perform Yield(x * 2) }
}
for a, b in pairs(2) { print(a, b) }
for w in words("w") { print(w) }
for d in doubled(3) { print(d) }
""", "0 0\n1 1\n2 4\nw-one\nw-two\n6\n4\n2\n")

    def test_generator_bodies_see_installed_handlers(self):
        self.output("""
class Scale {
    handle { Ask(x), k => k(x * 10) }
}
scaled(int n) {
    for i in 1..n { perform Yield(perform Ask(i)) }
}
apply (scale = Scale()) {
    for v in scaled(3) { print(v) }
}
""", "10\n20\n30\n")

    def test_generator_loops_are_inlined(self):
        self.source(COUNTDOWN + """
noinline int panic(IntegerOverflow) total(int n) {
    mut sum = 0
    for x in countdown(n) { sum += x }
    return sum
}
print(total(4))
""")
        self.assertEqual(self.command("run").stdout, b"10\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<countdown>", listing)

    def test_sums_lists_quantifiers_and_lazy_chains_consume_generators(self):
        self.output(COUNTDOWN + """
pairs(int n) {
    for i in 0..n { perform Yield((i, i * i)) }
}
names(str base) {
    for i in 0..2 { perform Yield(base + str(i)) }
}
print(sum(x * x for x in countdown(4)), sum(x for x in countdown(6) if x % 2 == 0))
print([x + 1 for x in countdown(3)], [a + b for a, b in pairs(3)])
let got = list(n + "!" for n in names("v"))
print(got, got.len())
print(some x in countdown(5): x == 2, every x in countdown(5): x > 0, some x in countdown(5): x > 9)
for y in (x * 10 for x in countdown(3) if x != 2) { print(y) }
print(sum(y for y in (x * 2 for x in countdown(3))))
""", "30 12\n[4, 3, 2] [0, 2, 6, 12]\n[v0!, v1!, v2!] 3\ntrue true false\n30\n10\n12\n")

    def test_generator_methods_read_their_receiver(self):
        self.output("""
class Bag {
    list(int) items
    int limit

    int panic(IntegerOverflow) twice(int x) { return x * 2 }

    evens() {
        for x in items {
            if (x % 2 == 0 && x <= limit) { perform Yield(this.twice(x)) }
        }
    }

    scaled(int by) {
        for x in items { perform Yield(x * by) }
    }
}
let bag = Bag([1, 2, 3, 4, 6, 8], 6)
for x in bag.evens() { print(x) }
print(sum(x for x in bag.scaled(10)), [x for x in Bag([5, 10], 100).evens()])
""", "4\n8\n12\n240 [20]\n")
        self.reject("class C {\n    int n\n    bump() {\n        n += 1\n        perform Yield(n)\n    }\n}\n"
                    "let c = C(1)\nfor x in c.bump() { print(x) }\n", "cannot change immutable binding")

    def test_untyped_generator_parameters_take_the_argument_type(self):
        self.output("""
pairs(a, b) {
    for x in a { for y in b { perform Yield((x, y)) } }
}
for x, y in pairs([1, 2], ["a", "b"]) { print(x, y) }
print(sum(x for x, _ in pairs([1, 2], [3.5])))
""", "1 a\n1 b\n2 a\n2 b\n3\n")

    def test_list_and_sum_take_a_generator_call_directly(self):
        self.output("""
squares(int n) {
    for i in 0..n { perform Yield(i * i) }
}
class Box {
    list(str) names
    loud() { for x in names { perform Yield(x + "!") } }
}
print(list(squares(3)), sum(squares(4)))
print(list(Box(["a", "b"]).loud()))
""", "[0, 1, 4, 9] 30\n[a!, b!]\n")

    def test_stored_generators_pause_and_resume(self):
        self.output(COUNTDOWN + """
grid(int rows, int cols) {
    for r in 0..rows - 1 {
        for c in 0..cols - 1 {
            if (r == 2 && c == 1) { return }
            perform Yield(r * 10 + c)
        }
        perform Yield(-1)
    }
}
let g = countdown(5)
for x in g {
    print(x)
    if (x == 3) { break }
}
for x in g { print(x) }
for x in g { print("never") }
let cells = grid(3, 3)
mut seen = 0
for v in cells {
    seen += 1
    if (seen == 4) { break }
}
for v in cells { print(v) }
""", "5\n4\n3\n2\n1\n10\n11\n12\n-1\n20\n")

    def test_stored_generators_nest_and_see_handlers(self):
        self.output(COUNTDOWN + """
class Scale {
    handle { Ask(x), k => k(x * 100) }
}
scaled(int n) {
    for i in 1..n { perform Yield(perform Ask(i)) }
}
int panic split(int n) {
    let g = scaled(n)
    mut total = 0
    for v in g {
        total += v
        if (v == 200) { break }
    }
    for v in g { total += v * 1000 }
    return total
}
apply (s = Scale()) { print(split(4)) }
let outer = countdown(2)
let inner = countdown(2)
for a in outer {
    for b in inner { print(a, b) }
    print(a)
}
""", "700300\n2 2\n2 1\n2\n1\n")

    def test_stored_generators_compile_to_a_step_function(self):
        self.source(COUNTDOWN + """
let g = countdown(3)
for x in g { print(x) }
""")
        self.assertEqual(self.command("run").stdout, b"3\n2\n1\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<countdown.next>", listing)

    def test_stored_generators_take_lists_strings_floats_and_bools(self):
        self.output("""
evens(list(int) nums, int limit) {
    for x in nums {
        if (x % 2 == 0 && x <= limit) { perform Yield(x) }
    }
}
halves(float x) {
    mut v = x
    while (v > 0.1) {
        perform Yield(v)
        v = v / 2.0
    }
}
marks(str prefix, int n) {
    for i in 0..n { perform Yield(prefix.len() + i == 4) }
}
mut data = [1, 2, 3, 4, 6, 8, 10]
let g = evens(data, 8)
for x in g {
    print(x)
    if (x == 4) { break }
}
data.append(12)
for x in g { print(x) }
let h = halves(1.0)
for v in h { print(v) }
let m = marks("abc", 2)
for b in m { print(b) }
""", "2\n4\n6\n8\n1.0\n0.5\n0.25\n0.125\nfalse\ntrue\nfalse\n")

    def test_generators_call_helpers_that_yield(self):
        self.output("""
upto(int n) {
    mut k = 0
    while (k < n) {
        if (k == 3) { return }
        perform Yield(k * 100)
        k += 1
    }
}
mid(int a) {
    perform Yield(a)
    upto(a)
    perform Yield(-a)
}
gen(int n) {
    for i in 1..n {
        let scale = i * 7
        mid(i)
        perform Yield(scale)
    }
}
for x in gen(4) {
    if (x == 200) { break }
    print(x)
}
print(sum(gen(2)))
let g = gen(5)
mut seen = 0
for x in g {
    print(x)
    seen += 1
    if (seen == 9) { break }
}
print("pause")
for x in g { print(x) }
""", "1\n0\n-1\n7\n2\n0\n100\n-2\n14\n3\n0\n100\n121\n1\n0\n-1\n7\n2\n0\n100\n-2\n14\npause\n"
             "3\n0\n100\n200\n-3\n21\n4\n0\n100\n200\n-4\n28\n5\n0\n100\n200\n-5\n35\n")

    def test_a_function_that_only_calls_a_generator_is_one(self):
        self.output("""
class Grid {
    int w

    cells(int row) {
        for c in 0..w - 1 { perform Yield(row * 10 + c) }
    }

    all(int rows) {
        for r in 0..rows - 1 { this.cells(r) }
    }
}
both(int a) {
    pair(a)
    pair(a + 1)
}
pair(int a) {
    perform Yield(a)
    perform Yield(a)
}
let grid = Grid(3)
for x in grid.all(2) { print(x) }
let g = both(5)
for x in g { print(x) }
""", "0\n1\n2\n10\n11\n12\n5\n5\n6\n6\n")

    def test_generator_calls_do_not_recurse(self):
        source = "down(int a) {\n    perform Yield(a)\n    if (a > 0) { down(a - 1) }\n}\n"
        self.reject(source + "for x in down(3) { print(x) }\n", "a generator function that drives itself recursively")
        self.reject(source + "let g = down(3)\nfor x in g { print(x) }\n", "a stored generator that calls itself")

    def test_generators_are_values(self):
        self.output("""
squares(int n) {
    for i in 1..n { perform Yield(i * i) }
}
halves(float x) {
    mut v = x
    while (v > 0.2) {
        perform Yield(v)
        v = v / 2.0
    }
}
pick(bool big) {
    if (big) { return squares(4) }
    return squares(2)
}
first_two(g) {
    let h = g
    let a = h.next() ?? 0
    let b = h.next() ?? 0
    return a + b
}
let small = pick(false)
let big = pick(true)
print(first_two(small), first_two(big))
let it = big
print(it.next() ?? -1)
for x in it { print(x) }
print(it.next() ?? -1)
for x in pick(false) { print(x) }
print(sum(x for x in halves(1.0)))
let h = halves(2.0)
print([v * 10.0 for v in h])
""", "5 5\n1\n4\n9\n16\n-1\n1\n4\n1.75\n[20.0, 10.0, 5.0, 2.5]\n")
        report = self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"first_two: algebraic result int", report)

    def test_generator_methods_and_records_are_kept_in_frames(self):
        self.output("""
struct Point {
    int x
    int y
}
class Grid {
    int w
    int h

    cells(int row) {
        for c in 0..w - 1 { perform Yield(row * 10 + c) }
    }

    all() {
        for r in 0..h - 1 { this.cells(r) }
    }
}
walk(Point start, int steps) {
    mut p = start
    for i in 1..steps {
        p.x += 1
        p.y += i
        perform Yield(p.x * 100 + p.y)
    }
}
let grid = Grid(3, 2)
let g = grid.all()
print(g.next() ?? -1)
for x in g { print(x) }
let w = walk(Point(1, 2), 3)
for v in w { print(v) }
print(sum(grid.all()))
""", "0\n1\n2\n10\n11\n12\n203\n305\n408\n36\n")

    def test_generator_values_keep_list_and_string_arguments(self):
        self.output("""
evens(list(int) xs, str tag) {
    for x in xs { if (x % 2 == 0) { perform Yield(x + tag.len()) } }
}
pick(list(int) xs) { return evens(xs, "") }
show(g) { for x in g { print(x) } }
make() {
    mut d = [1, 2, 3]
    let g = pick(d)
    d.append(8)
    return g
}
let g = evens([1, 2, 4], "ab")
let h = g
show(h)
show(evens([6, 7, 8], ""))
for x in g { print("again", x) }
mut m = make()
print(m.next() ?? -1)
print(m.next() ?? -1)
""", "4\n6\n6\n8\nagain 4\nagain 6\n2\n-1\n")

    def test_stored_generators_yield_records(self):
        self.output("""
dataclass Point { int x; int y }
walk(int n) {
    mut total = 0
    for i in 0..n {
        total += i
        perform Yield(Point(i, total))
    }
}
let g = walk(3)
for p in g { print(p.x, p.y) }
mut h = walk(2)
let first = h.next() ?? Point(-1, -1)
print(first.x, first.y)
for p in h { print("rest", p.x, p.y) }
make(int n) { return walk(n) }
for p in make(1) { print("m", p.x + p.y) }
""", "0 0\n1 1\n2 3\n3 6\n0 0\nrest 1 1\nrest 2 3\nm 0\nm 2\n")

    def test_stored_generators_keep_loop_bounds_across_a_yield(self):
        self.output("""
counts(int n) {
    mut i = 0
    while (i < n) bound(5) {
        perform Yield(i)
        i += 1
    }
}
pairs(int n) {
    for j in 0..n bound(3) { perform Yield(j * 10) }
}
let g = counts(4)
for x in g { print(x) }
for x in pairs(2) { print(x) }
let h = pairs(2)
for x in h { print("h", x) }
mut c = counts(5)
mut t = 0
for x in c { t += x }
print(t)
""", "0\n1\n2\n3\n0\n10\n20\nh 0\nh 10\nh 20\n10\n")
        self.fails("""
counts(int n) {
    mut i = 0
    while (i < n) bound(5) {
        perform Yield(i)
        i += 1
    }
}
let g = counts(7)
for x in g { print(x) }
""", "LoopBoundExceeded")

    def test_stored_generators_borrow_through_pointer_arguments(self):
        self.output("""
dataclass Acc { int total }
feed(Acc* a, int n) {
    for i in 0..n {
        a->total += i
        perform Yield(a->total)
    }
}
around(Acc* a) {
    return feed(a, 2)
}
show(g) {
    for x in g { print("show", x) }
}
mut acc = Acc(0)
let g = feed(&acc, 3)
for x in g { print(x) }
print(acc.total)
mut other = Acc(10)
mut h = around(&other)
print(h.next() ?? -1)
other.total = 100
show(h)
print(other.total)
""", "0\n1\n3\n6\n6\n10\nshow 101\nshow 103\n103\n")
        self.reject("""
dataclass Acc { int total }
feed(Acc* a, int n) {
    for i in 0..n { perform Yield(a->total + i) }
}
mk() {
    mut a = Acc(0)
    return feed(&a, 2)
}
mut h = mk()
print(h.next() ?? -1)
""", "cannot return a pointer into local value 'a'")

    def test_a_match_catches_failures_from_a_generator_body(self):
        source = """
int err check(int i) {
    if i == 2 { return err("bad two") }
    return i
}
counting(int n) {
    for i in 0..n { perform Yield(check(i)) }
}
noinline int panic total(int n) {
    match sum(counting(n)) { ok(v) => return v err(_) => return -1 }
}
noinline doubled(int n) {
    match [x * 2 for x in counting(n)] { ok(v) => print(v) err(e) => print("list", e) }
    match every x in counting(n): x < 5 { ok(v) => print(v) err(e) => print("every", e) }
}
let few = total(1)
let many = total(3)
print(few, many)
doubled(1)
doubled(3)
match total(4) { ok(v) => print("returned", v) }
"""
        self.output(source, "1 -1\n[0, 2]\ntrue\nlist bad two\nevery bad two\nreturned -1\n")
    def test_generators_install_handlers_of_their_own(self):
        self.output("""
class Tens {
    handle {
        Scale(v), k => k(v * 10)
    }
}
class Ones {
    handle {
        Scale(v), k => k(v + 1)
    }
}
walk(int n) {
    apply (t = Tens()) {
        for i in 1..n { perform Yield(perform Scale(i)) }
    }
    perform Yield(perform Scale(100))
}
apply (o = Ones()) {
    for x in walk(2) { print(x, perform Scale(x)) }
    let g = walk(1)
    for x in g { print("g", x, perform Scale(x)) }
}
""", "10 11\n20 21\n101 102\ng 10 11\ng 101 102\n")
        self.reject("""
walk(int n) {
    apply (budget = Fuel(100)) {
        for i in 1..n { perform Yield(i) }
    }
}
for x in walk(2) { print(x) }
""", "an apply inside a generator other than of handlers without state")

    def test_generator_handler_arms_may_end_the_generators_apply(self):
        self.output("""
class Stop {
    handle {
        Check(v), k => {
            if (v > 2) { return }
            k(v * 10)
        }
    }
}
walk(int n) {
    apply (s = Stop()) {
        for i in 1..n { perform Yield(perform Check(i)) }
        perform Yield(-1)
    }
    perform Yield(99)
}
for x in walk(5) { print(x) }
print("--")
for x in walk(2) { print(x) }
print("--")
let g = walk(4)
for x in g { print("g", x) }
mut h = walk(1)
print(h.next() ?? 0, h.next() ?? 0, h.next() ?? 0)
print(h.next() ?? 0)
""", "10\n20\n99\n--\n10\n20\n-1\n99\n--\ng 10\ng 20\ng 99\n10 -1 99\n0\n")

    def test_handler_arms_stop_the_apply_around_a_stored_generator(self):
        self.output("""
class Stop {
    handle {
        Check(v), k => {
            if (v > 2) {
                print("stop", v)
                return
            }
            k(v * 10)
        }
    }
}
walk(int n) {
    for i in 1..n { perform Yield(perform Check(i)) }
}
apply (s = Stop()) {
    let g = walk(5)
    for x in g { print(x) }
    print("not reached")
}
print("after one")
apply (s = Stop()) {
    mut h = walk(9)
    print(h.next() ?? -1)
    print(h.next() ?? -1)
    print(h.next() ?? -1)
    print("not reached")
}
print("after two")
apply (s = Stop()) {
    let g = walk(2)
    for x in g { print("ok", x) }
    print("reached")
}
""", "10\n20\nstop 3\nafter one\n10\n20\nstop 3\nafter two\nok 10\nok 20\nreached\n")
        self.reject("""
class Stop {
    handle {
        Check(v), k => {
            if (v > 2) { return }
            k(v * 10)
        }
    }
}
walk(int n) {
    for i in 1..n { perform Yield(perform Check(i)) }
}
drain(g) {
    for x in g { print(x) }
}
apply (s = Stop()) {
    drain(walk(5))
    print("after")
}
""", "14:5: error: unsupported feature in this development profile: pulling a stored generator whose handler arm for 'Check' may not resume, outside that arm's apply block")

    def test_loops_over_generators_across_pauses(self):
        self.output("inner(int n) {\n    for i in 1..n { perform Yield(i) }\n}\n"
                    "outer(int n) {\n    mut seen = 0\n    for x in inner(n) {\n        seen += 1\n        perform Yield(x * 10 + seen)\n    }\n"
                    "    perform Yield(-seen)\n}\n"
                    "let g = outer(3)\nprint(g.next() ?? -1)\nfor y in g { print(y) }\nprint(sum(outer(4)))\n",
                    "11\n22\n33\n-3\n106\n")

    def test_stored_generators_kept_across_yields(self):
        self.output("count(int n) {\n    for i in 1..n { perform Yield(i) }\n}\n"
                    "pairs(int n) {\n    let a = count(n)\n    let b = count(n)\n    _ = b.next()\n"
                    "    for x in a {\n        perform Yield(x * 10 + (b.next() ?? 0))\n    }\n}\n"
                    "let p = pairs(3)\nfor v in p { print(v) }\nprint(sum(pairs(4)))\n", "12\n23\n30\n109\n")

    def test_stored_generators_with_many_yields(self):
        self.output("many(int x) {\n" + "".join(f"    perform Yield(x + {i})\n" for i in range(150)) + "}\n"
                    "mut total = 0\nlet g = many(1)\nfor v in g { total += v }\nprint(total)\n", "11325\n")

    def test_stored_generators_keep_text_literals(self):
        self.output("labels(int n) {\n    prefix = \"item\"\n    for i in 0..n {\n        perform Yield(i)\n        print(prefix, i)\n    }\n}\n"
                    "g = labels(1)\nfor v in g { print(\"got\", v) }\n", "got 0\nitem 0\ngot 1\nitem 1\n")

    def test_stored_generator_limits(self):
        self.reject(COUNTDOWN + "let g = countdown(1)\nprint(g)\n", "cannot print a generator")
        self.reject("gen(int n) {\n    for x in [n, 2] { perform Yield(x) }\n}\nlet g = gen(1)\n"
                    "for x in g { print(x) }\n", "a loop other than a counted range, a named list or a generator call")
        self.reject("gen(int n) {\n    let xs = [n, 2]\n    for x in xs { perform Yield(x) }\n}\nlet g = gen(1)\n"
                    "for x in g { print(x) }\n", "keeping a value other than")
        self.reject("gen(int n) {\n    let s = str(n)\n    perform Yield(n)\n    print(s)\n}\nlet g = gen(1)\n"
                    "for x in g { print(x) }\n", "keeping a value other than a number, bool, record of them or text from a literal")
        self.reject("gen(int n) { perform Yield(str(n)) }\nlet g = gen(1)\nfor x in g { print(x) }\n",
                    "a stored generator yielding something other than a number, bool or record of them")

    def test_generator_function_errors(self):
        self.reject("gen() {\n    perform Yield(1)\n    perform Yield(\"two\")\n}\nfor x in gen() { print(x) }\n",
                    "cannot convert str to int")
        self.reject("gen() { perform Yield(1) }\ngen()\n", "calling a generator function as a statement runs nothing")
        self.reject("gen(int n) { perform Yield(n) }\nfor x in gen(1, 2) { print(x) }\n", "'gen' takes 1 argument")
        self.reject("gen() { perform Yield(1, 2) }\nfor x in gen() { print(x) }\n",
                    "a generator yields exactly one value")
        self.reject("gen() {\n    perform Yield(1)\n    return 3\n}\nfor x in gen() { print(x) }\n",
                    "returns no value")
        self.reject("rec(int n) {\n    perform Yield(n)\n    for x in rec(n - 1) { perform Yield(x) }\n}\n"
                    "for x in rec(3) { print(x) }\n", "a generator function that drives itself recursively")
        self.reject("gen() { perform Yield(1) }\nprint({x: 1 for x in gen()})\n",
                    "a dictionary or set built from a generator function")
        self.reject("gen() { perform Yield(1) }\nprint([x + y for x in gen() for y in 0..2])\n",
                    "several for clauses over a generator function")
        self.reject("gen() {\n    spawn work()\n    perform Yield(1)\n}\nwork() { print(1) }\n"
                    "for x in gen() { print(x) }\n", "inside a generator function driven by a for loop")

    def test_a_match_catches_typed_failures_from_a_generator_body(self):
        source = """
struct Broken { int at }
struct Stopped { int code }
int err(Broken) panic(Stopped) check(int i) {
    if i == 2 { return err(Broken(i)) }
    if i == 7 { panic(Stopped(i * 10)) }
    return i
}
inner(int from, int to) {
    for i in from..to { perform Yield(check(i)) }
}
outer(int from, int to) {
    inner(from, to)
    perform Yield(100)
}
noinline show(int from, int to) {
    match sum(outer(from, to)) {
        ok(v) => print("sum", v)
        err(Broken b) => print("broken", b.at)
        panic(Stopped s) => print("stopped", s.code)
    }
}
int err(Broken) panic(Stopped | IntegerOverflow) walk(int from, int to) {
    int total = 0
    for v in outer(from, to) { total += v }
    return total
}
show(0, 1)
show(1, 3)
show(6, 8)
match walk(3, 4) { ok(v) => print(v) err(Broken b) => print(b.at) panic(Stopped s) => print(s.code) }
match walk(1, 3) { ok(v) => print(v) err(Broken b) => print(b.at) panic(Stopped s) => print(s.code) }
let g = outer(1, 2)
print(g.next() ?? -1)
match g.next() { ok(v) => print(v) none => print("none") err(Broken b) => print("held", b.at) }
"""
        self.output(source, "sum 101\nbroken 2\nstopped 70\n107\n2\n1\nheld 2\n")
        report = self.command("lower", "--inference-all", "--require-algebraic-result").stdout
        self.assertIn(b"show: algebraic result void", report)

    def test_a_generator_resource_is_rolled_back_or_refused(self):
        source = """
linear(commit, fail=rollback) struct Tx {
    int id
}
commit(Tx t) {
    id = destruct t
    print("commit", id)
}
rollback(Tx t) {
    id = destruct t
    match print("rollback", id) { err(_) => {} }
}
struct Broken { int at }
int err(Broken) check(int i) {
    if i == 2 { return err(Broken(i)) }
    return i
}
counting(int n) {
    perform Yield(n)
    tx = Tx(n)
    print("checked", check(n))
    commit(tx)
}
"""
        self.output(source + """
walk(int n) {
    int total = 0
    for v in counting(n) { total += v }
    print("total", total)
}
walk(1)
match walk(2) { ok(_) => print("done") err(Broken b) => print("broken", b.at) err(_) => print("other") }
""", "checked 1\ncommit 1\ntotal 1\nrollback 2\nbroken 2\n")
        self.reject(source + "match sum(counting(2)) { ok(v) => print(v) err(_) => print(\"caught\") }\n",
                    "linear value 'tx' is not ended on this normal path")
