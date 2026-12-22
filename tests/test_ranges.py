import random

from support import CompilerCase


class RangeTests(CompilerCase):
    def test_source_loop_keeps_only_unresolved_checks(self):
        self.source("""walk(list(int) xs) {
    for (i = 0; i < xs.len(); i++) { print(xs[i]) }
}
entry(int n) {
    xs = [1, 2, 3, 4, 5]
    for (i = 0; i < 5; i++) { print(xs[i]) }
    print(xs[n])
    walk(xs)
}
entry(int.parse(read_line(stdin)))
""")
        listing = self.command("lower").stdout
        indexed = b"\n".join(line for line in listing.splitlines() if b"indexed load" in line)
        self.assertEqual(indexed.count(b"proved OutOfBounds"), 2)
        self.assertEqual(indexed.count(b"check OutOfBounds"), 1)
        self.assertEqual(listing.count(b"proved IntegerOverflow"), 2)
        self.assertEqual(self.command("run", stdin=b"2\n").stdout, b"1\n2\n3\n4\n5\n3\n1\n2\n3\n4\n5\n")
        self.assertIn(b"OutOfBounds", self.command("run", stdin=b"5\n", status=1).stderr)
        self.assertIn(b"OutOfBounds", self.command("run", stdin=b"-1\n", status=1).stderr)

    def test_typed_total_functions(self):
        self.output("""int increment(int x) {
    if x < 2147483647 { return x + 1 }
    return x
}
int index(int n, list(int) values) {
    if n < 0 { return 0 }
    if n >= values.len() { return 0 }
    return values[n]
}
int ratio(int n) {
    if n == 0 { return 0 }
    return floordiv(123, n)
}
print(increment(2147483647), increment(-1), ratio(0), ratio(-10))
print(index(1, [1, 2]), index(-1, [1]), index(1, [1]))
""", "2147483647 0 0 -13\n2 0 0\n")
        self.assertIn(b"proved DivisionByZero", self.command("lower").stdout)

    def test_cast_and_shift_refinement(self):
        self.output("""uint8 clamp(int n) {
    if n < 0 { return 0 }
    if n > 255 { return 255 }
    return (uint8) n
}
int power(int n) {
    if n < 0 { return 0 }
    if n > 30 { return 0 }
    return 1 << n
}
print(clamp(23), clamp(-1), clamp(999), power(30), power(31), power(-1))
""", "23 0 255 1073741824 0 0\n")
        listing = self.command("lower").stdout
        for reason in ["CastOutOfRange", "InvalidShift", "IntegerOverflow"]:
            self.assertIn(f"proved {reason}".encode(), listing)

    def test_invalidation_after_length_and_index_changes(self):
        for mutation in ["xs = [0]", "_ = xs.pop()", "k = 5", "xs = xs[1:]", "_ = xs.remove(0)"]:
            with self.subTest(mutation=mutation):
                self.source(f"""bad(list(int) xs, int k) {{
    if k < 0 {{ return 0 }}
    if k >= xs.len() {{ return 0 }}
    {mutation}
    return xs[k]
}}
print(bad([1, 2], 1))
""")
                self.assertIn(b"check OutOfBounds", self.command("lower").stdout)
                self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)

    def test_unrelated_condition_and_overwrite(self):
        for body in [
            "ok = n >= 0; n = -1; if ok { return xs[n] }",
            "k = xs.len(); xs = [0]; if n < k { return xs[n] }",
            "if n >= 0 { n = n + 1; return xs[n] }",
            "if n < xs.len() { if n > 0 { n = 8 }; return xs[n] }",
            "if n < xs.len() { for i in 1..2 { n = n + i }; return xs[n] }",
        ]:
            with self.subTest(body=body):
                self.fails(f"""get(int n, list(int) xs) {{
    {body}
    return 0
}}
print(get(1, [0, 1]))
""", "OutOfBounds")

    def test_dangerous_boundaries_keep_checks(self):
        for body, reason in [
            ("n = -2147483648\nprint(floordiv(n, -1))", "IntegerOverflow"),
            ("n = 0\nprint(10 % n)", "DivisionByZero"),
            ("n = 31\nprint(1 << n)", "IntegerOverflow"),
            ("n = 32\nprint(1 >> n)", "InvalidShift"),
            ("n = 256\nprint((uint8) n)", "CastOutOfRange"),
            ("xs = [1, 2]\nprint(xs[-3])", "OutOfBounds"),
            ("xs = [1, 2]\nxs[2] = 1", "OutOfBounds"),
            ("xs = [1, 2]\nfor (i = 0; i <= xs.len(); i++) { print(xs[i]) }", "OutOfBounds"),
        ]:
            with self.subTest(body=body):
                self.fails(body, reason)

    def test_budget_exhaustion_keeps_checks(self):
        self.source("f(int n) { if n >= 0 { return n - 1 }; return 0 }\nprint(f(1))")
        self.assertIn(b"proved IntegerOverflow", self.command("lower").stdout)
        self.assertIn(b"check IntegerOverflow", self.command("lower", "--proof-budget", "0").stdout)
        self.assertEqual(self.command("run").stdout, self.command("run", "--proof-budget", "0").stdout)

    def test_caller_union_and_propagated_return_ranges(self):
        self.output("""int incr(int n) { return n + 1 }
int twice(int n) { return incr(n) * 2 }
int total() { return twice(3) + twice(8) }
print(total())
""", "26\n")
        listing = self.command("lower").stdout
        self.assertEqual(listing.count(b"proved IntegerOverflow"), 3)
        self.assertNotIn(b"check IntegerOverflow", listing)

    def test_callers_must_all_be_safe(self):
        self.source("""incr(int n) { return n + 1 }
pair(int n) { return incr(n) }
print(pair(21))
print(incr(int.parse(read_line(stdin))))
""")
        self.assertIn(b"check IntegerOverflow", self.command("lower").stdout)
        r = self.command("run", stdin=b"2147483647\n", status=1)
        self.assertEqual(r.stdout, b"22\n")
        self.assertIn(b"IntegerOverflow", r.stderr)

    def test_relational_call_arguments(self):
        self.source("""int get(int k, list(int) xs) { return xs[k] }
int at(int k, list(int) xs) {
    if k < 0 { return -1 }
    if k >= xs.len() { return -1 }
    return get(k, xs)
}
print(at(int.parse(read_line(stdin)), [4, 5, 6]))
""")
        self.assertIn(b"proved OutOfBounds", self.command("lower").stdout)
        for k, reply in [(-1, -1), (0, 4), (2, 6), (3, -1), (2147483647, -1)]:
            self.assertEqual(self.command("run", stdin=f"{k}\n".encode()).stdout, f"{reply}\n".encode())

    def test_relations_are_for_the_actual_argument(self):
        self.source("""get(int k, list(int) xs) { return xs[k] }
at(int k, list(int) xs, list(int) ys) {
    if k < 0 { return -1 }
    if k >= xs.len() { return -1 }
    return get(k, ys)
}
print(at(int.parse(read_line(stdin)), [4, 5, 6], [0]))
""")
        self.assertIn(b"check OutOfBounds", self.command("lower").stdout)
        self.assertIn(b"OutOfBounds", self.command("run", stdin=b"1\n", status=1).stderr)

    def test_failed_propagation_cannot_hide_an_unsafe_call_site(self):
        self.source("""get(int k, list(int) xs) { return xs[k] }
at(int k) {
    for (j = 0; j < 1; j++) {
        if j == 0 { return get(k, [1]) }
    }
    return 0
}
print(get(0, [1, 2, 3]))
print(at(int.parse(read_line(stdin))))
""")
        for budget in [0, 1, 3, 8, 25, 10000]:
            with self.subTest(budget=budget):
                r = self.command("run", "--proof-budget", str(budget), stdin=b"1\n", status=1)
                self.assertIn(b"OutOfBounds", r.stderr)

    def test_call_edit_rechecks_proof_and_machine_fragment(self):
        program = """inc(int x) { return x + 1 }
twice(int x) { return inc(x) * 2 }
main() { print(twice(INPUT)) }
"""
        for n, fails in [(11, False), (2147483647, True), (0, False), (1073741823, True)]:
            with self.subTest(n=n):
                self.source(program.replace("INPUT", str(n)))
                warm = self.command("run", status=int(fails))
                cold = self.command("run", "--no-cache", status=int(fails))
                self.assertEqual((warm.stdout, warm.stderr), (cold.stdout, cold.stderr))
                if fails:
                    self.assertIn(b"IntegerOverflow", warm.stderr)
                else:
                    self.assertEqual(warm.stdout, f"{2 * (n + 1)}\n".encode())

    def test_recursive_edges_join_with_external_calls(self):
        self.fails("""int panic grow(int n) recursion(3) {
    if n == 0 { return 0 }
    return grow(n + 1)
}
print(grow(2147483646))
""", "IntegerOverflow")

    def test_random_control_flow_differential(self):
        rng = random.Random(7331)
        for count in range(16):
            lines = ["""apply_op(int x, int n, list(int) xs) {
    if n < 0 { return x }
    for (j = 0; j < n; j++) {
        if j < xs.len() { x = x + xs[j] }
        if x < -100 { x = -x }
        if x > 100 { x = floordiv(x, 3) }
    }
    return x
}"""]
            expected = []
            for _ in range(10):
                items = [rng.randrange(-70, 71) for _ in range(count + 1)]
                x, n = rng.randrange(-200, 201), rng.randrange(-1, count + 4)
                lines.append(f"print(apply_op({x}, {n}, {items}))")
                for j in range(n):
                    if j < len(items):
                        x += items[j]
                    if x < -100:
                        x = -x
                    if x > 100:
                        x //= 3
                expected.append(str(x))
            self.source("\n".join(lines))
            reference = ("\n".join(expected) + "\n").encode()
            self.assertEqual(self.command("run").stdout, reference)
            self.assertEqual(self.command("run", "--proof-budget", "0").stdout, reference)
