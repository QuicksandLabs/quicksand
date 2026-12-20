from support import CompilerCase


WINDOW = """sum_window(list(int) xs, int lo, int n) {
    total = 0
    precheck (lo >= 0, lo + n <= xs.len()) {
        for (i = lo; i < lo + n; i++) {
            total += xs[i]
        }
    }
    return total
}
print(sum_window([1, 2, 3, 4, 5], int.parse(read_line(stdin)), int.parse(read_line(stdin))))
"""


class PrecheckTests(CompilerCase):
    def test_window(self):
        self.source(WINDOW)
        listing = self.command("lower").stdout
        self.assertIn(b"indexed load  proved OutOfBounds", listing)
        self.assertIn(b"line 3  add  check IntegerOverflow", listing)
        self.assertIn(b"line 4  add  proved IntegerOverflow", listing)
        self.assertIn(b"line 5  add  check IntegerOverflow", listing)
        for lo, n, result in [(1, 3, 9), (0, 5, 15), (5, 0, 0), (0, -1, 0), (4, 1, 5)]:
            for budget in [0, 10000]:
                r = self.command("run", "--proof-budget", str(budget), stdin=f"{lo}\n{n}\n".encode())
                self.assertEqual(r.stdout, f"{result}\n".encode())
        for text in [b"-1\n2\n", b"4\n2\n", b"100\n0\n"]:
            self.assertIn(b"panic at line 3: PrecheckFailed", self.command("run", stdin=text, status=1).stderr)
        self.assertIn(b"panic at line 3: IntegerOverflow",
                      self.command("run", stdin=b"1\n2147483647\n", status=1).stderr)
        self.source(WINDOW.replace("1, 2, 3, 4, 5", "2147483647, 1"))
        self.assertIn(b"panic at line 5: IntegerOverflow",
                      self.command("run", stdin=b"0\n2\n", status=1).stderr)

    def test_conditions_run_in_order_before_body(self):
        self.output("""seen(int n, bool result) { print(n); return result }
run(bool yes) {
    precheck (seen(1, true), seen(2, yes), seen(3, true)) { print(4) }
}
match run(false) { panic(PrecheckFailed e) => print(e) }
run(true)
""", "1\n2\nPrecheckFailed\n1\n2\n3\n4\n")

    def test_option_binding_and_error_propagation(self):
        self.output("""get(int n) {
    if n == 0 { return none }
    if n < 0 { return err("negative") }
    return n
}
entry(int n) {
    precheck (x = get(n), y = get(x + 1), x < 10) { return x + y }
}
print(entry(3))
match entry(0) { panic(e) => print(e) }
match entry(-1) { err(e) => print(e) }
match entry(10) { panic(e) => print(e) }
""", "7\nPrecheckFailed\nnegative\nPrecheckFailed\n")
        self.reject("precheck (v = 2) { print(v) }", "optional value")
        self.reject("xs = [1]\nprecheck (v = xs.min()) { print(v) }\nprint(v)", "undefined name")
        self.reject("xs = [1]\nprecheck (v = xs.min()) { v = 2 }", "immutable")

    def test_unused_and_malformed(self):
        self.reject("precheck () {}", "at least one condition")
        self.reject("precheck (42) {}", "bool")
        self.source("precheck (true) { print(23) }")
        self.assertIn(b"precheck does not cover", self.command("check").stderr)
        self.assertIn(b"warnings treated as errors", self.command("build", "-Werror", status=1).stderr)

    def test_discharge_and_invalidate_across_cached_calls(self):
        program = """ratio(int x) {
    precheck (x != 0) { return floordiv(100, x) }
}
main() { print(ratio(ARG)) }
"""
        for argument in [4, 0, -3, 0, 2]:
            with self.subTest(argument=argument):
                self.source(program.replace("ARG", str(argument)))
                listing = self.command("lower").stdout
                self.assertIn(b"proved DivisionByZero", listing)
                self.assertEqual(b"proved PrecheckFailed" in listing, argument != 0)
                status = int(argument == 0)
                cached = self.command("run", status=status)
                cold = self.command("run", "--no-cache", status=status)
                self.assertEqual((cached.stdout, cached.stderr), (cold.stdout, cold.stderr))
                if argument:
                    self.assertEqual(cached.stdout, f"{100 // argument}\n".encode())
                else:
                    self.assertIn(b"PrecheckFailed", cached.stderr)

    def test_bounds_invalidation(self):
        for mutation in ["xs.clear()", "xs = [1]", "_ = xs.pop()", "_ = xs.remove(0)",
                         "if i == 0 { xs.clear() }", "i = 10"]:
            with self.subTest(mutation=mutation):
                self.source(f"""access(list(int) xs, int i) {{
    precheck (i >= 0, i + 4 <= xs.len()) {{
        print(xs[i])
        {mutation}
        print(xs[i + 3])
    }}
}}
access([1, 2, 3, 4], int.parse(read_line(stdin)))
""")
                for budget in [0, 1, 4, 16, 10000]:
                    r = self.command("build", "--proof-budget", str(budget), status=1)
                    self.assertIn(b"precheck at line 2 invalidated", r.stderr)
                    self.assertIn(b"at line 4", r.stderr)

    def test_unreachable_mutation_does_not_invalidate_later_access(self):
        self.source("""get(int i, list(int) xs, bool skip) {
    precheck (i >= 0, i < xs.len()) {
        if skip { xs.clear(); return 0 }
        return xs[i]
    }
}
print(get(1, [4, 5], false), get(0, [4, 5], true))
""")
        for budget in [0, 1, 3, 10000]:
            self.assertEqual(self.command("run", "--proof-budget", str(budget)).stdout, b"5 0\n")

    def test_unrelated_arithmetic_with_and_without_elimination(self):
        self.source("""get(int i, list(int) xs) {
    precheck (i >= 0, i < xs.len()) {
        print(xs[i])
        xs.clear()
        value = 7
        print(value + 1)
    }
}
get(1, [4, 5])
""")
        for budget in [0, 1, 4, 10000]:
            self.assertEqual(self.command("run", "--proof-budget", str(budget)).stdout, b"5\n8\n")

    def test_replacement_precheck_and_length_growth(self):
        self.source("""get(list(int) xs, int i) {
    precheck (i >= 0, i < xs.len()) {
        xs.append(6)
        print(xs[i])
        _ = xs.pop()
        precheck (i >= 0, i < xs.len()) { print(xs[i]) }
    }
}
get([4, 5], int.parse(read_line(stdin)))
""")
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"5\n5\n")
        self.assertEqual(self.command("lower").stdout.count(b"proved OutOfBounds"), 2)

    def test_changed_divisor(self):
        self.reject("""ratio(int x) {
    precheck (x != 0) {
        x = 0
        return floordiv(1, x)
    }
}
print(ratio(int.parse(read_line(stdin))))
""", "precheck at line 2 invalidated")

    def test_unrelated_checked_access_survives(self):
        self.source("""read(list(int) xs, int i, int other) {
    precheck (i >= 0, i < xs.len()) {
        print(xs[i])
        return xs[other]
    }
}
print(read([1, 2], int.parse(read_line(stdin)), int.parse(read_line(stdin))))
""")
        self.assertIn(b"check OutOfBounds", self.command("lower").stdout)
        r = self.command("run", stdin=b"0\n2\n", status=1)
        self.assertIn(b"OutOfBounds", r.stderr)
        self.assertEqual(r.stdout, b"1\n")

    def test_clearing_aliases_and_views_leaves_other_owners_intact(self):
        self.output("""xs = ["one", "two"]
ys = xs[:]
xs.clear()
xs.append("third")
print(xs, ys)
ys.clear()
print(ys, xs)
""", "[third] [one, two]\n[] [third]\n")
