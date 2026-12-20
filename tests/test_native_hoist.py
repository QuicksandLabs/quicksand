import json
import re

from support import CompilerCase
from test_native_abi import body


def loops(code):
    result = []
    for line in code.splitlines():
        match = re.match(r"^([0-9a-f]+)\s+\w+\s+j\w+ 0x([0-9a-f]+)", line)
        if match:
            end, start = (int(field, 16) for field in match.groups())
            if start < end:
                result.append((start, end))
    return result


class LoopMotion(CompilerCase):
    calc = """calc(int n, int x) {
    total = 0
    for i in 1..n {
        total += hoist(x*x) + i
    }
    return total
}
"""
    branch = """calc(int n, bool flag) {
    total = 0
    unswitch(flag) for i in 1..n {
        if flag { total += i } else { total -= i }
    }
    return total
}
"""
    combined = """calc(bool flag, int n, int x) {
    total = 0
    unswitch(flag) while n > 0 {
        v = hoist(x*x)
        if flag { total += v } else { total -= v }
        n--
    }
    return total
}
"""

    def listing(self, *flags):
        return body(self.command("build", "--asm", "--target=v1", *flags).stdout.decode(), "calc")

    def test_checked_product_before_latch_and_after_empty_guard(self):
        self.output(self.calc + "print(calc(5, 3), calc(0, 2147483647))", "60 0\n")
        self.assertIn(b"hoist", self.command("lower").stdout)
        code = self.listing()
        sites = re.findall(r"(?m)^([0-9a-f]+)\s+\w+\s+imul ", code)
        self.assertEqual(len(sites), 1, code)
        self.assertEqual(len(loops(code)), 1, code)
        first, _ = loops(code)[0]
        self.assertLess(int(sites[0], 16), first, code)
        self.fails(self.calc + "print(calc(1, 2147483647))", "IntegerOverflow")
        self.assertIn(b"line 4", self.command("run", status=1).stderr)

    def test_guarded_while_and_for(self):
        source = """calc(int n, int x) {
    t = 0
    peel(2) unroll(3) while n > 0 {
        a = hoist(x*x)
        n--
        if n == 5 { continue }
        t += a+n
    }
    return t
}
print(calc(0, 2147483647), calc(8, 3))
"""
        self.output(source, "0 86\n")
        self.assertEqual(self.listing().count("imul "), 1)
        self.output(source.replace("while n > 0", "for (; n > 0; )"), "0 86\n")
        self.output(source.replace("a = hoist(x*x)", "a = hoist x*x"), "0 86\n")
        self.fails(source.replace("calc(0,", "calc(1,"), "IntegerOverflow")

    def test_multiple_hoists_preserve_first_failure(self):
        source = """calc(int n, int x, list(int) xs) {
    t = 0
    for i in 1..n {
        a = hoist(x*x)
        b = hoist(xs[0])
        t += a + b + i
    }
    return t
}
"""
        self.output(source + "print(calc(0, 2147483647, []), calc(3, 2, [7]))", "0 39\n")
        self.fails(source + "print(calc(1, 2147483647, []))", "IntegerOverflow")
        self.fails(source + "print(calc(1, 1, []))", "OutOfBounds")

    def test_hoist_in_condition_and_nested_loop(self):
        self.output("""calc(int n, int x) {
    total = 0
    unroll(3) while n > hoist(x*x) {
        total += hoist(x*x)
        n--
    }
    return total
}
print(calc(17, 3))
""", "72\n")
        self.output("""calc(int n, int x) {
    total = 0
    unroll(3) for i in 0..n {
        total += hoist(x*x) + i
        for j in 1..i { total += hoist(i*2) + j }
    }
    return total
}
print(calc(5, 3))
""", "214\n")

    def test_speculation_safe_arithmetic_and_bounded_access(self):
        self.output("""calc(int n, double x, wrap int y) {
    double f = 0.0
    wrap int total = 0
    while n > 0 {
        f += hoist(x*x)
        total += hoist(y*y)
        n--
    }
    print(f, total)
}
calc(5, 3.0, 3)
""", "45.0 45\n")
        self.output("""calc(list(int) xs, int k, int n) {
    t = 0
    for i in 1..n { t += hoist(xs[k]) + i }
    return t
}
print(calc([4, 5, 6], 1, 3), calc([], 5, 0))
""", "21 0\n")

    def test_unsafe_or_undefined_motion(self):
        for source, reason in [
            ("print(hoist(1+2))", "inside a runtime loop"),
            ("x = 2\nfor i in 1..3 { print(hoist(i*2)) }", "defined or changed"),
            ("x = 2\nfor i in 1..3 { print(hoist(x*x)); x++ }", "defined or changed"),
            ("xs = [2]\nfor i in 1..3 { print(hoist(xs[0])); xs[0]++ }", "defined or changed"),
            ("xs = [2]\nfor i in 1..3 { print(hoist(xs.len())); xs.append(i) }", "defined or changed"),
            ("for i in 1..3 { print(hoist([i])) }", "scalar expression"),
            ("for i in 1..3 { print(hoist(hoist(7))) }", "inside a runtime loop"),
            ("foo(int x) { return x }\nfor i in 1..3 { print(hoist(foo(1))) }", "pure expression"),
            ("f(int x, bool b) { for i in 1..3 { if b { print(hoist(x*x)) } } }", "speculative failures"),
            ("f(int x) { for i in 1..3 { print(i); print(hoist(x*x)) } }", "speculative failures"),
        ]:
            with self.subTest(source=source):
                self.reject(source, reason)

    def test_motion_preserves_alias_validation(self):
        source = """struct Big { int64 x; int64 y; int64 z }
a = Big(1, 2, 3)
b = a
for i in 1..3 {
    print(hoist(a.x))
    b.x += 1
}
print(b.x)
"""
        self.reject(source, "use of moved value 'a'")
        self.output(source.replace("b = a", "b = copy(a)"), "1\n1\n1\n4\n")

    def test_two_specialized_bodies_one_condition(self):
        self.output(self.branch + "print(calc(10, true), calc(10, false), calc(0, true))", "55 -55 0\n")
        self.assertIn(b"unswitch", self.command("lower").stdout)
        code = self.listing()
        self.assertEqual(len(loops(code)), 2, code)
        for start, end in loops(code):
            tests = [line for line in code.splitlines() if re.match(r"^[0-9a-f]+\s", line) and
                     start <= int(line.split()[0], 16) <= end and "test " in line]
            self.assertFalse(tests, code)
        self.assertEqual(code.count("sub "), 1, code)

    def test_compared_conditions_and_repeated_branches(self):
        source = self.branch.replace("bool flag", "int k").replace("flag", "k < 5")
        source = source.replace("else { total -= i }", "else { total -= i }\n        if k < 5 { total += 2 }")
        self.output(source + "print(calc(10, 4), calc(10, 6), calc(0, 5))", "75 -55 0\n")

    def test_multiple_forms_and_loop_exit(self):
        calls = "print(calc(10, true), calc(10, false), calc(0, true))"
        for header in ["for (i=1; i<=n; i++)", "for i in 1..n"]:
            for bias in ["", "likely ", "unlikely "]:
                with self.subTest(header=header, bias=bias):
                    source = self.branch.replace("for i in 1..n", header).replace("if flag", bias+"if flag")
                    self.output(source + calls, "55 -55 0\n")
        source = self.branch.replace("else { total -= i }", "else { total -= i }\n        if i == 3 { goto done }")
        self.output(source.replace("return total", "done: return total") + calls, "6 -6 0\n")
        self.output(self.branch.replace("total += i", "if i == 3 { return total }; total += i")
                    .replace("total -= i", "if i == 2 { break }; total -= i") + calls, "3 -1 0\n")

    def test_short_circuit_and_nested_specializations(self):
        for test, positive, negative in [("i > 2 && flag", 49, -55), ("i <= 2 || flag", 55, -49),
                                         ("flag && i > 2", 49, -55), ("flag || i <= 2", 55, -49)]:
            self.output(self.branch.replace("if flag", "if " + test) + "print(calc(10, true), calc(10, false))",
                        f"{positive} {negative}\n")
        self.output("""calc(int n, bool yes, bool no) {
    total = 0
    unswitch(yes) for i in 1..n {
        if yes { total += i } else { total -= i }
        unswitch(no) for j in 1..i {
            if no { total += j } else { total -= j }
        }
    }
    return total
}
print(calc(4, true, true), calc(4, true, false), calc(4, false, true), calc(4, false, false))
""", "30 -10 10 -30\n")

    def test_unswitch_interleave_residual_and_empty(self):
        self.output("""calc(list(int) xs, bool yes, int x) {
    total = 0
    unswitch(yes) interleave(4) for i in xs {
        v = hoist(x*x)
        if yes { total += v+i } else { total -= v+i }
    }
    return total
}
print(calc([1, 2, 3, 4, 5], true, 3), calc([2, 3, 4], false, -1), calc([], true, 2147483647))
""", "60 -12 0\n")

    def test_unswitch_invalidations(self):
        for source, reason in [
            (self.branch.replace("if flag", "flag = false\n        if flag"), "defined or changed"),
            (self.branch.replace("if flag", "if n < 3"), "matching branch"),
            (self.branch.replace("if flag", "if !flag"), "matching branch"),
            (self.branch.replace("unswitch(flag)", "unswitch(n)"), "requires bool"),
            (self.branch.replace("unswitch(flag)", "unswitch(flag) unswitch(flag)"), "duplicate unswitch"),
            ("unswitch(true) print(1)", "requires a loop"),
        ]:
            with self.subTest(source=source):
                self.reject(source, reason)

    def test_coverage_counts_source_predicates(self):
        self.source(self.combined + """
test "exercise" {
    assert calc(true, 4, 3) == 36
    assert calc(false, 2, 3) == -18
    assert calc(false, 0, 2147483647) == 0
}
""")
        rows = json.loads(self.command("cover", "--format=json").stdout)["coverage"]
        checks = [(r["line"], r["outcome"], r["hits"]) for r in rows if r["name"] == "calc" and r["kind"] == "branch"]
        self.assertCountEqual(checks, [(3, "true", 6), (3, "false", 3), (5, "true", 4), (5, "false", 2)])

    def test_cache_queries_and_explicit(self):
        source = self.combined + "print(calc(true, 4, 3), calc(false, 2, 3), calc(false, 0, 2147483647))"
        self.source(source)
        self.assertIn(b"hoist, unswitch", self.command("build", "--diff").stdout)
        self.output(source, "36 -18 0\n")
        code = self.listing("-j1")
        self.assertEqual(self.listing("-j4"), code)
        self.assertEqual(self.listing("-j2", "--no-cache"), code)
        query = "select kind,line from exprs where kind='hoist'"
        for flags in [(), ("--no-update",), ("--no-cache",)]:
            result = self.command("query", "--format=json", *flags, query)
            self.assertEqual(json.loads(result.stdout), [{"kind": "hoist", "line": 4}])
        explicit = self.command("explicit", "--observed", "--level=bindings").stdout
        self.assertIn(b"unswitch(flag)", explicit)
        self.assertIn(b"hoist(x*x)", explicit)
        self.output(explicit, "36 -18 0\n")
