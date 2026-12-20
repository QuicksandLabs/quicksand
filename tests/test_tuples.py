from support import CompilerCase


class IndexedTargets(CompilerCase):
    def test_direct_call_prepares_addresses_in_order(self):
        prefix = """
argument() { print("argument"); return 9 }
position(int v) { print(v); return v }
pair(int x) { print("call"); return x, x + 1 }
xs = [1, 2]
ys = [0, 8]
"""
        self.output(prefix + """
xs[position(0)], ys[position(1)] = pair(argument())
print(xs, ys)
""", "argument\n0\n1\ncall\n[9, 2] [0, 10]\n")
        self.source(prefix + "xs[position(3)], ys[position(1)] = pair(argument())")
        failed = self.command("run", status=1)
        self.assertEqual(failed.stdout, b"argument\n3\n")
        self.assertIn(b"OutOfBounds", failed.stderr)

    def test_indexed_swap(self):
        self.output("""
xs = [1, 2]
ys = ["a", "b"]
zs = [[1], [2]]
xs[0], xs[1] = xs[1], xs[0]
ys[0], ys[1] = ys[1], ys[0]
zs[0], zs[1] = zs[1], zs[0]
zs[0].append(8)
print(xs, ys, zs)
""", "[2, 1] [b, a] [[2, 8], [1]]\n")

    def test_dependent_or_overlapping_targets(self):
        source = "xs = [0, 1]\nys = [4, 8]\ni = 0\n"
        for targets in [
            "i, xs[i]",
            "xs[i + 1], i",
            "xs[0], ys[xs.pop()]",
            "xs[0], ys[xs[0]]",
            "ys[xs[0]], xs[0]",
            "xs[1], xs[1]",
            "xs[0], xs[-1]",
        ]:
            with self.subTest(targets=targets):
                self.reject(source + targets + " = 1, 2", "overlapping tuple assignment")

    def test_indexed_target_is_also_argument(self):
        source = """
(int first, int last) pair(list(int) xs) { first = xs[0]; last = xs[1] }
xs = [3, 2]
xs[0], value = pair(xs)
print(xs, value)
"""
        self.reject(source, "may read the argument after writing 'first'")
        self.output(source.replace("pair(xs)", "pair(copy(xs))"), "[3, 2] 2\n")

    def test_indexed_target_preserves_failure_rule(self):
        source = """
(int a, int b)? pair(int n) { a = 1; if n == 0 { return none }; b = n }
xs = [9]
xs[0], value = pair(0)
"""
        self.reject(source, "bind to a new name first")


class NamedResults(CompilerCase):
    def test_bare_and_implicit_return(self):
        self.output("""
(int lo, int hi) bounds(int n) {
    lo = 0
    if n > 0 { hi = n; return }
    hi = lo
}
pair = bounds(5)
a, b = bounds(-1)
print(pair, pair.0, pair.hi, a, b)
""", "(lo=0, hi=5) 0 5 0 0\n")

    def test_destructure_and_swap(self):
        self.output("""
(str left, str right) labels(bool reverse) {
    left, right = "a", "b"
    if reverse { left, right = right, left }
}
print(labels(false), labels(true))
""", "(left=a, right=b) (left=b, right=a)\n")

    def test_early_return_and_branch_assignment(self):
        self.output("""
(int x, int y) origin(int n) {
    if n < 0 { return 0, 0 }
    if n == 0 { x = 1 } else { x = n }
    y = x
    if false { return }
}
print(origin(-1), origin(0), origin(5))
""", "(x=0, y=0) (x=1, y=1) (x=5, y=5)\n")

    def test_definite_assignment(self):
        for body in [
            "hi = n",
            "if n > 0 { lo = 1 }; hi = n",
            "while n > 0 { lo = n; break }; hi = n",
            "for x in 1..n { lo = x }; hi = n",
            "if n < 0 { return }; lo = 0; hi = n",
            "hi = lo; lo = n",
            "lo += 1; hi = n",
            "lo, hi = n, lo",
        ]:
            with self.subTest(body=body):
                self.reject(f"(int lo, int hi) bounds(int n) {{ {body} }}", "named result 'lo' may be uninitialized")
        self.reject("(str x, int n) err label() { x += \"A\"; n = 4 }", "named result 'x' may be uninitialized")

    def test_nested_results(self):
        source = "((int x, int y) point, int n) group() { "
        self.output(source + "point = (x=1, y=2); point.x = 4; n = point.y }\nprint(group())",
                    "(point=(x=4, y=2), n=2)\n")
        self.reject(source + "point.x = 1; point.y = 2; n = 0 }", "named result 'point' may be uninitialized")

    def test_method_and_alias(self):
        self.output("""
type Range = (int lo, int hi)
class Span {
    int lo
    int hi
    (int lo, int hi) bounds() { lo = this.lo; hi = this.hi }
}
Range reverse(Span span) { lo = span.hi; hi = span.lo }
s = Span(3, 5)
print(s.bounds(), reverse(s))
""", "(lo=3, hi=5) (lo=5, hi=3)\n")

    def test_contract_observes_explicit_return(self):
        self.output("""
(int lo, int hi) panic bounds(int n)
    ensures result.lo == lo && result.hi == hi && hi == old(n) {
    lo = 0
    if n > 0 { return (lo=3, hi=n) }
    hi = n
}
print(bounds(5), bounds(-4))
""", "(lo=3, hi=5) (lo=0, hi=-4)\n")
        self.fails("""
(int lo, int hi) panic f() ensures lo == 4 { lo = 4; hi = 5; return 2, 3 }
print(f())
""", "PostconditionFailed")
        self.reject("(int a, int b) panic f() ensures a == old(a) { return 1, 2 }", "no prior value")

    def test_conflicting_names(self):
        self.reject("(int lo, int hi) f(int lo) { return lo, 1 }", "cannot shadow 'lo'")
        self.reject("(int result, int x) f() { return 1, 2 }", "reserved result name")
        self.reject("(int a, int a) f() { return 1, 2 }", "duplicate tuple field")

    def test_needs_identical_shape_and_order(self):
        self.output("""
(int, int) plain((int, int) pair) { return pair }
pair = (lo=2, hi=5)
(int, int) another = pair
print(plain(pair), plain((left=1, right=2)), another, ((int)3, (int)4))
""", "(2, 5) (1, 2) (2, 5) (3, 4)\n")
        self.reject("(int lo, int hi) bounds() { return (hi=1, lo=2) }", "expected tuple field 'lo'")
        self.reject("(int, int) plain() { return (lo=1, lo=2) }", "duplicate tuple field")
        for arg in ["(1, 2)", "(hi=1, lo=2)", "(lo=1, high=2)", "(lo=1, hi=0.0)"]:
            with self.subTest(arg=arg):
                self.reject(f"read((int lo, int hi) p) {{ return p.hi }}\np = {arg}\nprint(read(p))",
                            "cannot convert")

    def test_all_64_outputs(self):
        fields = ", ".join(f"int x{i}" for i in range(64))
        body = "; ".join(f"x{i} = {i}" for i in range(63))
        prefix = f"({fields}) many() {{ {body}"
        self.output(prefix + "; x63 = 63 }\np = many()\nprint(p.x63, p.x0)", "63 0\n")
        self.reject(prefix + " }", "named result 'x63' may be uninitialized")

    def test_mutation_and_cleanup(self):
        self.output("""
(str name, list(int) nums) err group(int n) {
    name = "entry"
    name += str(n)
    nums = [n]
    nums.append(2)
}
exercise() heap(4096) {
    for i in 1..10000 {
        label, numbers = group(i)
        assert numbers[0] == i && numbers[1] == 2
        assert label.startswith("entry")
    }
}
exercise()
print(group(5))
""", "(name=entry5, nums=[5, 2])\n")

    def test_implicit_return_cannot_read_moved_output(self):
        self.reject("""
(list(int) xs, int n) err pair() {
    ys = [1]
    xs = ys
    ys.append(2)
    n = 0
}
""", "use of moved value 'xs'")
        self.reject("""
(int lo, int hi) pair() {
    lo, hi = 3, 4
    match lo = panic("bad") { panic(_) => {} }
}
""", "use of moved value 'lo'")

    def test_existing_target_with_failures_before_writes(self):
        self.output("""
(int lo, int hi)? err bounds(int n) {
    if n == 0 { return none }
    if n == 1 { err("bad") }
    lo, hi = n, 4
}
t = (lo=7, hi=8)
for i in 0..2 {
    match t = bounds(i) {
        none => print(t)
        err(_) => print(t)
        ok(_) => print(t)
    }
}
""", "(lo=7, hi=8)\n(lo=7, hi=8)\n(lo=2, hi=4)\n")

    def test_reject_writes_before_failure_only_on_existing_fields(self):
        prefix = """
(int lo, int hi)? err bounds(int n) {
    lo = n
    if n == 0 { return none }
    if n == 1 { err("bad") }
    hi = 4
}
"""
        for assignment in [
            "t = (lo=7, hi=8)\nt = bounds(0)",
            "t = (lo=7, hi=8)\nmatch t = bounds(1) { err(_) => print(t) }",
            "a, b = 7, 8\na, b = bounds(0)",
            "a = 7\na, b = bounds(1)",
            "struct S { (int lo, int hi) pair }\ns = S((lo=1, hi=2))\ns.pair = bounds(0)",
        ]:
            with self.subTest(assignment=assignment):
                self.reject(prefix + assignment, "bind to a new name first")
        for assignment in ["t = bounds(0)", "b = 7\na, b = bounds(0)", "b = 7\n_, b = bounds(1)"]:
            self.source(prefix + assignment)
            self.command("check")
        self.output(prefix + """
t = (lo=7, hi=8)
for i in 0..2 {
    match bounds(i) { ok(v) => t = v err(_) => {} none => {} }
    print(t)
}
""", "(lo=7, hi=8)\n(lo=7, hi=8)\n(lo=2, hi=4)\n")

    def test_propagated_and_caught_failure(self):
        source = """
maybe(int n) { if n == 0 { err("bad") }; return 4 }
(int lo, int hi)? err bounds(int n) {
    if n == 1 { return none }
    lo = n
    hi = maybe(n)
}
t = (lo=7, hi=8)
for i in 0..2 {
    match t = bounds(i) { none => print(t) err(_) => print(t) ok(_) => print(t) }
}
"""
        self.reject(source, "bind to a new name first")
        safe = source.replace("hi = maybe(n)", "hi = match maybe(n) { ok(v) => v err(_) => 2 }")
        self.output(safe, "(lo=0, hi=2)\n(lo=0, hi=2)\n(lo=2, hi=4)\n")

    def test_panic_consumes_existing_target(self):
        self.reject("""
(int lo, int hi) panic bounds(int n) { lo = n; if n == 1 { panic("bad") }; hi = 4 }
t = (lo=3, hi=4)
match t = bounds(1) { panic(_) => print(t) }
""", "use of moved value 't'")

    def test_existing_argument_field_order(self):
        source = """
(list(int) xs, int n) size((list(int) xs, int n) pair) {
    xs = pair.xs
    n = pair.xs.len()
}
p = (xs=[8, 4], n=6)
p = size(p)
print(p)
"""
        self.reject(source, "use copy(...) on the argument")
        self.output(source.replace("size(p)", "size(copy(p))"), "(xs=[8, 4], n=2)\n")
        self.output(source.replace("size((", "size(copy ("), "(xs=[8, 4], n=2)\n")
        self.output(source.replace("pair.xs.len()", "pair.n"), "(xs=[8, 4], n=6)\n")

    def test_destructured_target_is_also_argument(self):
        source = """
(list(int) data, int n) size(list(int) xs) { data = xs; n = xs.len() }
xs = [8, 4]
xs, n = size(xs)
print(xs, n)
"""
        self.reject(source, "may read the argument after writing 'data'")
        self.output(source.replace("size(xs)", "size(copy(xs))"), "[8, 4] 2\n")
        safe = source.replace("data = xs; n = xs.len()", "n = xs.len(); data = xs")
        self.output(safe, "[8, 4] 2\n")

    def test_in_place_across_branches(self):
        source = """
(int a, int b, int c, int d, int e) rotate(bool flag, (int a, int b, int c, int d, int e) p) {
    if flag { a = p.e } else { a = 0 }
    b = p.a
    c = p.b
    d = p.c
    e = p.d
}
p = (a=1, b=2, c=3, d=4, e=5)
p = rotate(p=p, flag=true)
print(p)
"""
        self.reject(source, "may read the argument after writing 'a'")
        self.output(source.replace("p=p", "p=copy(p)"), "(a=5, b=1, c=2, d=3, e=4)\n")

    def test_cached_result_change(self):
        source = """
(int lo, int hi) bounds(int n) { lo = 0; hi = n }
print(bounds(5).hi)
"""
        self.output(source, "5\n")
        self.output(source, "5\n")
        for change, diagnostic in [("int hi", "no field 'hi'"), ("hi = n", "may be uninitialized")]:
            self.source(source.replace(change, "int high" if change == "int hi" else ""))
            cached = self.command("check", status=1)
            fresh = self.command("check", "--no-cache", status=1)
            self.assertEqual(cached.stderr, fresh.stderr)
            self.assertIn(diagnostic, cached.stderr.decode())
