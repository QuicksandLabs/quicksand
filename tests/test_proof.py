import hashlib
import itertools
import random

from support import CompilerCase, QS


class ProofTests(CompilerCase):
    def test_each_caller_establishes_precondition(self):
        template = """positive(int x) prove requires x > 0 { return x }
dispatch_value(int x) {
    if x > 0 { return positive(x) }
    return 0
}
print(dispatch_value(-4), dispatch_value(6), positive(LAST))
"""
        for last in [1, 0, -1, 2, 17, -4, 5]:
            with self.subTest(last=last):
                self.source(template.replace("LAST", str(last)))
                if last <= 0:
                    error = self.command("build", status=1).stderr
                    self.assertIn(b"proof-only clause is false", error)
                    self.assertIn(b"main.q:6:", error)
                else:
                    result = self.command("run", "-j4")
                    self.assertEqual(result.stdout, f"0 6 {last}\n".encode())
                    self.assertEqual(result.stdout, self.command("run", "--no-cache", "-j1").stdout)

    def test_mutating_argument_invalidates_prior_fact(self):
        self.reject("""positive(int x) prove requires x > 0 { return x }
bad(int x) {
    if x > 0 {
        x = -35
        return positive(x)
    }
    return 0
}
print(bad(5))
""", "proof-only clause is false")

    def test_successful_returns_and_old(self):
        self.output("""int positive(int x) prove ensures result >= 0 {
    if x < 0 { return 0 }
    return x
}
int identity(int x) prove ensures result == old(x) { return x }
int size(list(int) a) prove ensures result == old(a).len() { return a.len() }
print(identity(-7), identity(9), positive(-9), positive(8), size([5]), size([]))
""", "-7 9 0 8 1 0\n")
        self.reject("""int replace(int x) prove ensures result == old(x) { x = 5; return x }
print(replace(-5))
""", "proof-only clause is false")
        self.reject("""int grow(list(int) a) prove ensures result == old(a).len() { a.append(3); return a.len() }
print(grow([0]))
""", "proof-only clause")

    def test_calls_through_unknown_input(self):
        self.source("""int accept(int n) prove requires 0 <= n < 10 { return n }
check(int n) {
    if n >= 0 && n < 10 {
        prove assert 0 <= n < 10
        print(accept(n))
    }
}
check(int.parse(read_line(stdin)))
""")
        for n in [-10, 0, 9, 10, 2147483647]:
            self.assertEqual(self.command("run", stdin=f"{n}\n".encode()).stdout, f"{n}\n".encode() if 0 <= n < 10 else b"")
        self.source(self.path.read_text().replace("n < 10", "n < 11", 2).replace("0 <= n < 11", "0 <= n < 10"))
        self.assertIn(b"proof-only clause", self.command("check", status=1).stderr)

    def test_guards_and_nonzero(self):
        self.output("""check(int x) requires x >= 0 && x < 256 {
    prove assert 0 <= x < 256
    if x != 0 { prove assert x != 0 }
    if x > 0 { prove assert floordiv(100, x) >= 0 }
    return x
}
print(check(0), check(255))
""", "0 255\n")

    def test_proof_must_be_defined(self):
        for expression, value in [("x + 1 > x", 2147483647), ("floordiv(1, x) >= 0", 0),
                                  ("x * x >= 0", 1073741824)]:
            with self.subTest(expression=expression):
                self.reject(f"f(int x) {{ prove assert {expression}\nreturn x }}\nprint(f({value}))", "predicate may fail")

    def test_loop_back_edges(self):
        self.output("""i = 0
while i < 20 prove invariant i >= 0 {
    prove assert i < 20
    i++
    if i == 7 { continue }
}
print(i)
""", "20\n")
        self.reject("""i = 0
while i < 10 prove invariant i >= 0 { i = -1; continue }
print(i)
""", "proof-only clause")
        self.reject("""i = 1
while i > 0 prove invariant i >= 0 { i = -1; break }
print(i)
""", "proof-only clause")

    def test_ghost_erasure(self):
        plain = """int identity(int x) {
    return x
}
int pass(int x) {
    if x >= 0 {

        return identity(x)
    }
    return 0
}
print(pass(-1), pass(3))
"""
        for flags in [(), ("--target=v1",)]:
            self.source(plain)
            self.command("build", "-o", "one", *flags)
            self.source(plain.replace("identity(int x)", "identity(int x) prove ensures result == old(x)")
                        .replace("\n\n        return identity", "\n        prove assert x >= 0\n        return identity"))
            self.command("build", "-o", "two", *flags)
            self.assertEqual((self.work / "one").read_bytes(), (self.work / "two").read_bytes())

    def test_short_circuit_order_and_branch_hints(self):
        for hint, op in itertools.product(["", "likely ", "unlikely "], ["&&", "||"]):
            condition = "x > 0" if op == "&&" else "x < 0"
            source = f"""test_value(int n) {{ print(n); return n < 8 }}
choose(int x) {{
    if {hint}{condition} {op} test_value(x) {{ print("yes") }}
    else {{ print("no") }}
}}
choose(-1)
choose(2)
choose(9)
"""
            with self.subTest(op=op, hint=hint):
                last = "2\nyes\n9\nno\n"
                self.output(source, ("no\n" if op == "&&" else "yes\n") + last)

    def test_chained_condition_evaluates_middle_once(self):
        self.output("""seen(int n) { print(n, end=" "); return n }
check(int x) {
    if unlikely 0 <= seen(x) < seen(5) { print("inside") }
    else { print("outside") }
}
check(-1)
check(3)
check(5)
""", "-1 outside\n3 5 inside\n5 5 outside\n")

    def test_report_separates_ordinary_and_mandatory(self):
        self.source("""advance(int x) prove requires x > 0 {
    prove assert x > 0
    return x + 1
}
check(int x) {
    if 0 < x < 10 { print(advance(x)) }
}
check(int.parse(read_line(stdin)))
""")
        status = self.command("prove", "--status").stdout
        self.assertIn(b"prove assert  discharged by range analysis", status)
        self.assertIn(b"prove requires  discharged by range analysis", status)
        self.assertIn(b"IntegerOverflow  discharged", status)
        self.assertIn(b"WriteFailed  runtime", status)
        self.assertIn(b"Open 0", status)
        detail = self.command("prove", "--show", "check").stdout
        self.assertIn(b"main.q:6:", detail)
        self.assertIn(b"main.q:1:", detail)
        self.assertIn(b"requires x > 0", detail)
        self.assertNotIn(b"prove assert", detail)
        self.command("prove", "--status", "missing", status=1)
        self.assertEqual(list(self.work.iterdir()), [self.path])

    def test_open_goals_are_reported_without_an_executable(self):
        self.source("""f(int x) {
    prove assert x > 2
    prove assert x < -5
    prove assert false
    return x
}
print(f(int.parse(read_line(stdin))))
""")
        results = self.command("prove", "--show", status=1).stdout
        self.assertIn(b"Build blocked", results)
        self.assertIn(b"Open 3", results)
        self.assertIn(b"assert  false", results)
        self.assertIn(b"assert  open", results)
        assumptions = self.command("prove", "--assumptions", status=1).stdout
        self.assertNotIn(b"Candidate SHA-256", assumptions)
        self.assertIn(b"Program proof  unverified", assumptions)
        self.assertIn(b"proof-only clause", self.command("build", status=1).stderr)
        self.assertFalse((self.work / "main").exists())

    def test_trust_report_hashes_the_actual_files(self):
        compiler_digest = hashlib.sha256(QS.read_bytes()).hexdigest().encode()
        generic = self.command("prove", "--assumptions").stdout
        self.assertIn(compiler_digest, generic)
        self.assertIn(b"Compiler proof  unverified", generic)
        self.assertIn(b"Independent replay  unavailable", generic)
        self.assertNotIn(b"Candidate SHA-256", generic)
        self.source('print("Hello, world!")')
        self.command("build")
        output = (self.work / "main").read_bytes()
        identity = hashlib.sha256(output).hexdigest().encode()
        report = self.command("prove", "--assumptions").stdout
        self.assertIn(compiler_digest, report)
        self.assertIn(identity, report)
        self.assertIn(b"Required extensions above x86-64-v1   none", report)
        cache = self.work / "cache" / "quicksand"
        records = [p.read_bytes() for p in cache.glob("*.bin") if compiler_digest in p.read_bytes()]
        self.assertTrue(any(identity in data and b"compiler proof" in data and b"program proof" in data
                            for data in records))
        self.assertEqual((self.work / "main").read_bytes(), output)

    def test_library_report_and_foreign_precondition(self):
        self.source("int nonnegative(int n) prove ensures result >= 0 { return 0 if n < 0 else n }")
        report = self.command("prove", "--assumptions", "--lib", "shared", "main.q").stdout
        self.assertIn(b"Native entry  C exports", report)
        self.assertIn(b"Candidate SHA-256", report)
        self.assertEqual(list(self.work.iterdir()), [self.path])
        self.source("int external(int n) prove requires n >= 0 { return n }")
        result = self.command("build", "--lib", "archive", "main.q", status=1)
        self.assertIn(b"external entry", result.stderr)

    def test_proof_change_is_visible_in_build_review(self):
        self.source("f(int x) { prove assert x > 0; return x }\nprint(f(42))")
        self.command("build")
        self.source("f(int x) { prove assert true; return x }\nprint(f(42))")
        report = self.command("build", "--diff").stdout
        self.assertIn(b"proof assert #1", report)
        self.assertIn(b"discharged by range analysis -> discharged by constant evaluation", report)

    def test_exhaustion_never_reuses_a_bigger_budget(self):
        self.source("f(int x) { prove assert x >= 0; return x }\nprint(f(11))")
        self.command("build", "--proof-budget", "100")
        old = (self.work / "main").read_bytes()
        for amount in [0, 1, 2, 3, 4]:
            with self.subTest(budget=amount):
                problem = self.command("build", "--proof-budget", str(amount), status=1)
                self.assertIn(b"proof", problem.stderr)
                self.assertEqual(old, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", "--proof-budget", "100").stdout, b"11\n")

    def test_interval_claims_agree_with_exhaustive_byte_inputs(self):
        rng = random.Random(93540)
        blocks = []
        expected = []
        for index in range(24):
            a, b = sorted(rng.sample(range(-127, 128), 2))
            bound = b + (1 if index % 2 == 0 else 0)
            blocks.append(f"""f{index}(int8 x) {{
    if {a} <= x <= {b} {{ prove assert x < {bound} }}
}}
""")
            expected.append(all(x < bound for x in range(-128, 128) if a <= x <= b))
        self.source("\n".join(blocks) + "\nprint(1)")
        output = self.command("prove", "--status", status=1).stdout.decode()
        for index, proved in enumerate(expected):
            block = output.split(f"f{index}(int8)\n", 1)[1].splitlines()[0]
            self.assertEqual("discharged" in block, proved, block)
