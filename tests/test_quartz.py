import json
import random

from support import CompilerCase


class Quartz(CompilerCase):
    def test_inline_proof_has_no_runtime_cost(self):
        with_proof = "f(int x) { assert x - x == 0 by omega; return x }\nprint(f(4))"
        self.source(with_proof)
        self.command("build", "-j4", "-Werror")
        image = (self.work / "main").read_bytes()
        self.assertEqual(self.command("run").stdout, b"4\n")
        self.source(with_proof.replace("assert x - x == 0 by omega; ", ""))
        self.command("build", "--no-cache", "-j1")
        self.assertEqual(image, (self.work / "main").read_bytes())

    def test_status_records_kernel_replay(self):
        self.source("f(int x) { assert x + x != 1 by omega; return x }\nprint(f(1), f(-6))")
        report = self.command("prove", "--show", "f").stdout
        self.assertIn(b"discharged by Quartz", report)
        self.assertRegex(report, rb"omega.*3 certificates, [1-9]\d* kernel steps")
        self.assertIn(b"0   Open 0", report)
        model = self.command("lean", "--export", "f").stdout
        self.assertIn(b"apply linearCut", model)
        self.assertEqual(model.count(b"theorem fn_f_0_assert_1_arithmetic_"), 3)
        self.assertNotIn(b"sorry", model)
        self.assertNotIn(b"native_decide", model)

    def test_domains_and_unrepresentable_intermediates(self):
        self.reject("f(int x) {assert x+1 > x by omega; return x}", "predicate may fail")
        self.reject("f(int x, int y) {assert x-y == x-y by omega;return x}", "predicate may fail")
        self.reject("f(int x) { assert x+x != 1 by omega;return x }\nprint(f(2147483647))",
                    "predicate may fail")
        self.reject("f(int x) {assert x*x >= 0 by omega;return x}", "unsupported input")
        self.source("f(int x) {if x < 2147483647 {assert x+1 > x by omega};return x}")
        self.command("check")
        self.source("f(int8 x) { assert (int)x + 1 > (int)x by linarith;return x }")
        self.command("check")

    def test_branch_and_early_return(self):
        cases = [
            "if x < y { assert y > x by omega }",
            "if x < y {return -1};assert x >= y by omega",
            "if x < y {assert y>x by omega} else {assert x>=y by auto}",
            "if x!=y {assert y!=x by auto}",
            "if x==y {assert x-y==0 by omega}",
            "if x < y && y < z {assert z > x by linarith}",
            "if x < y { if y < z {assert x < z by linarith} }",
            "if x < y { if x==1 {return 1}; assert x<y by omega }",
            "if x >= y {assert (long)x - (long)y >= 0 by positivity}",
        ]
        for body in cases:
            with self.subTest(body=body):
                self.source("f(int x, int y, int z) {" + body + ";return x}")
                self.command("check")

    def test_branches_never_supply_stale_evidence(self):
        failures = [
            "if x < y {assert x >= y by omega}",
            "if x < y {x=y; assert y > x by omega}",
            "if x < y {y=x; assert y > x by omega}",
            "if x < y {return -1};assert x < y by auto",
            "if x < y {assert y > x by omega};assert x < y by omega",
            "if x < y || y >= 0 {assert x < y by omega}",
            "if x < y && y < z {assert x > z by linarith}",
            "if x >= y {assert (long)x - (long)y > 0 by omega}",
        ]
        for body in failures:
            with self.subTest(body=body):
                self.reject("f(int x, int y, int z) {" + body + ";return x}", "does not follow")
        self.reject("f(int x, int y) {if x>=y { assert x-y>=0 by omega };return x}", "predicate may fail")

    def test_contract_precedes_the_goal(self):
        source = "f(int x,int y) requires x<y {assert x<y by omega;return x}"
        self.source(source)
        self.command("check")
        self.reject(source.replace("requires x<y", "requires x>y"), "does not follow")

    def test_short_circuit_and_chained_comparisons(self):
        self.source("""f(int x, int y) {
    assert x < y || x == y || x > y by omega
    assert x <= 0 || x - 1 < x by auto
    assert x >= y || x <= y by omega
    return x
}""")
        self.command("check")
        self.reject("f(int x){assert x <= 0 || x + 1 > x by omega;return x}", "predicate may fail")

    def test_decide_closed_terms(self):
        self.source("""assert floordiv(10, 5) == 2 by decide
assert 3 + 4 == 7 by norm_num
assert true by auto
""")
        self.command("fmt", "--check")
        self.command("check")
        self.reject("assert 1 > 2 by decide", "false")

    def test_missing_proof_blocks_artifacts(self):
        for name in ("sorry", "axiom", "native_decide", "trust", "admit"):
            with self.subTest(name=name):
                self.reject("assert true by " + name, "unknown Quartz tactic")
        self.source("assert true by hole")
        self.assertIn(b"proof hole", self.command("prove", "--show", status=1).stdout)
        self.assertIn(b"proof hole", self.command("build", status=1).stderr)
        self.assertFalse((self.work / "main").exists())

    def test_cache_invalidation_and_exhaustion(self):
        self.source("f(int x){assert x > 0 by omega;return x}\nprint(f(6))")
        self.command("build")
        before = (self.work / "main").read_bytes()
        for n in (0, 1, 2, 3, 5, 10):
            result = self.command("build", "--proof-budget", str(n), status=1)
            self.assertIn(b"proof budget exhausted", result.stderr)
            self.assertEqual(before, (self.work / "main").read_bytes())
        self.command("build", "--proof-budget", "100")
        self.source(self.path.read_text().replace("f(6)", "f(-1)"))
        self.assertIn(b"false", self.command("build", status=1).stderr)
        self.assertEqual(before, (self.work / "main").read_bytes())

    def test_exhaustive_small_domains(self):
        rng = random.Random(3957)
        cases = []
        for _ in range(140):
            a, b, c, d = [rng.randrange(-8, 9) for _ in range(4)]
            lo, hi = sorted(rng.sample(range(-10, 11), 2))
            op = rng.choice(["<", "<=", "==", "!=", ">", ">="])
            code = f"x*({a}) + ({b}) {op} x*({c}) + ({d})"
            def holds(x):
                left, right = a*x + b, c*x + d
                return {"<": left < right, "<=": left <= right, "==": left == right,
                        "!=": left != right, ">": left > right, ">=": left >= right}[op]
            cases.append((code, lo, hi, all(map(holds, range(lo, hi+1)))))
        for j, (code, lo, hi, valid) in enumerate(cases):
            with self.subTest(code=code, lo=lo, hi=hi):
                self.source(f"f(int x) {{ assert {code} by omega; return x }}\nprint(f({lo}),f({hi}))")
                self.command("check", "-j1" if j % 2 else "-j4", status=0 if valid else 1)

    def test_named_lemma_checks_every_step_but_emits_nothing(self):
        program = 'print("ready")\n'
        lemma = """
lemma middle(int x, int y, int z)
requires x < y
requires y < z
ensures x < z
{
    have x <= y by omega
    have y <= z by omega
    by auto
}
"""
        self.source(lemma + program)
        self.command("build", "-Werror", "-j4")
        image = (self.work / "main").read_bytes()
        self.assertNotIn(b"middle", image)
        self.assertEqual(self.command("run").stdout, b"ready\n")
        report = self.command("prove", "--show", "middle").stdout
        self.assertIn(b"lemma middle(int, int, int)", report)
        self.assertIn(b"Discharged 3   Runtime 0   Open 0", report)
        self.assertEqual(report.count(b"discharged by Quartz"), 3)
        model = self.command("lean", "--export", "middle").stdout
        self.assertIn(b".premise ", model)
        self.assertIn(b"apply linearCut", model)
        self.assertNotIn(b"sorry", model)
        self.source("\n" * lemma.count("\n") + program)
        self.command("build", "--no-cache", "-j1")
        self.assertEqual(image, (self.work / "main").read_bytes())
        self.source(lemma.replace("have x <= y", "have x > y") + program)
        failed = self.command("build", status=1)
        self.assertIn(b"does not follow", failed.stderr)
        self.assertEqual(image, (self.work / "main").read_bytes())
        report = self.command("prove", "--show", "middle", status=1).stdout
        self.assertIn(b"Discharged 0   Runtime 0   Open 3", report)

    def test_named_lemma_requires_defined_arithmetic(self):
        self.source("""
lemma odd(int8 x) ensures (int)x + (int)x != 1 { by omega }
lemma trivial(bool b) ensures b || !b { by decide }
lemma two(int x) ensures x<=x ensures x>=x { by auto }
lemma bounded(int x) requires x < 2147483647 ensures x+1>x { by linarith }
""")
        self.command("check", "-Werror")
        self.assertIn(b"Discharged 5", self.command("prove", "--show").stdout)
        self.reject("lemma bad(int x) ensures x+1>x { by omega }", "predicate may fail")
        self.reject("lemma bad(int x) requires x+1>x ensures true { by omega }", "predicate may fail")
        self.reject("lemma wrong(int x) ensures x==x ensures x!=x {by omega}", "does not follow")
        self.reject("lemma wrong(bool x) ensures x { by decide }", "does not follow")
        self.reject("lemma ghost_side_effect(int x) ensures print(x) {by decide}", "pure expression")
        self.reject("lemma unfinished(int x) ensures x==x {hole}", "proof hole")
        self.reject("lemma too(int x) ensures x>=x steps(1) {by omega}", "proof budget exhausted")

    def test_lemma_names_and_types(self):
        lemma = "lemma same(int x) ensures x==x {by omega}\n"
        self.reject(lemma + "same(int x) {return x}", "conflicts with a declaration")
        self.reject(lemma + lemma, "duplicate lemma")
        self.reject(lemma + "print(same(1))", "undefined function")
        self.reject("lemma missing(int x) requires x>0 {by omega}", "needs an ensures")
        self.reject("lemma bad(x) ensures x==x {by omega}", "requires a fixed integer or boolean")
        self.reject("lemma bad(int x) ensures x {by omega}", "requires bool")
        self.reject("lemma bad(int x) ensures true {by native_decide}", "unknown Quartz tactic")
        self.reject("lemma bad(int x) ensures true requires false {by auto}", "must precede")
        self.source(lemma)
        result = self.command("lean", "--conform", "same", status=1)
        self.assertIn(b"has no native execution", result.stderr)

    def test_forward_references_and_lemma_arguments(self):
        ordered = "lemma ordered(int x,int y) requires x<y ensures x<=y {by omega}\n"
        via = "lemma via(int a,int b) requires a<b ensures a<=b {by ordered(y=b,x=a)}\n"
        clauses = """
lemma reverse(int x,int y) requires y<x ensures x>=y {
    have y<=x by via(y,x)
    by auto
}
f(int a,int b) {
    if a<b {
        assert a<=b by ordered(a,b)
        assert b>=a by reverse(b,a)
    }
    return a
}
print(f(2,3),f(3,2))
"""
        for source in (ordered + via + clauses, clauses + via + ordered):
            self.output(source, "2 3\n")
            self.command("check", "-Werror")
            report = self.command("prove", "--show").stdout
            self.assertIn(b"by reverse,", report)
            self.assertIn(b"by via,", report)
            self.assertIn(b"Discharged 6", report)
        self.reject(ordered + via.replace("a<b", "true"), "does not follow")
        self.reject(ordered + via.replace("a<=b", "a==b"), "does not follow")
        self.reject(ordered + via.replace("y=b,x=a", "a,b,a"), "too many lemma arguments")
        self.reject(ordered + via.replace("y=b,x=a", "a"), "missing lemma argument")
        self.reject(ordered + via.replace("x=a", "y=a"), "duplicate lemma argument")
        self.reject(ordered + via.replace("x=a", "z=a"), "unknown lemma parameter")
        self.reject(ordered + via.replace("x=a", "x=true"), "cannot convert bool")
        self.reject(via, "unknown lemma")

    def test_lemma_preconditions_apply_even_to_true_goals(self):
        lemma = "lemma positive(int x) requires x>0 ensures x>=0 {by omega}\n"
        self.reject(lemma + "assert true by positive(0)", "does not follow")
        self.reject(lemma + "assert true by positive(print(1))", "pure expression")
        self.reject(lemma + "f(int x) {assert true by positive(x+1);return x}", "predicate may fail")
        self.reject(lemma + "f(int x) {assert true by positive(x);return x}", "does not follow")
        self.source(lemma + "assert true by positive(3)")
        self.command("check")
        self.source(lemma + "f(int a) {if a>0 {assert true by positive(a)};return a}")
        self.command("check")
        self.source(lemma + "lemma empty() ensures true { by decide }\nassert true by empty()")
        self.command("check")

    def test_dependency_cycles_and_stale_evidence(self):
        self.reject("lemma cyclic(int a) ensures true {by cyclic(a)}", "cyclic lemma")
        a = "lemma a(int x) ensures x>=x {by b(x)}\n"
        b = "lemma b(int y) ensures y>=y {by omega}\n"
        self.reject(a + b.replace("omega", "a(y)"), "cyclic lemma")
        program = a + b + 'assert true by a(5)\nprint("ok")'
        self.source(program)
        self.command("build", "-j1")
        saved = (self.work / "main").read_bytes()
        self.source(program.replace("by omega", "hole"))
        self.assertIn(b"proof hole", self.command("build", "-j4", status=1).stderr)
        self.assertEqual(saved, (self.work / "main").read_bytes())
        report = self.command("prove", "--show", status=1).stdout
        self.assertIn(b"Discharged 0", report)
        self.assertIn(b"Open 3", report)
        self.source(program.replace("y>=y", "y>y"))
        self.assertIn(b"does not follow", self.command("build", status=1).stderr)
        self.source(program)
        self.assertEqual(self.command("run", "-j4").stdout, b"ok\n")

    def test_lemma_search_uses_signature_and_expression_patterns(self):
        self.source("""
lemma self(int x) ensures x==x {by omega}
lemma trivial() ensures true {by decide}
lemma order(int left, int right) requires left<right ensures left<=right {by omega}
lemma bounded(int8 x) ensures (int)x+1 > (int)x {by omega}
lemma flag(bool b) ensures b || !b {by decide}
lemma unknown(int x,int y) ensures x==y {hole}
""")
        for query, expected in (
            ("ord", "order(left, right)"), ("?a == ?a", "self(x)"), ("?x:int == ?x", "self(x)"),
            ("?a <= ?b", "order(left, right)"), ("?a, ?a", "order(left, right)"),
            ("(int, _) -> bool", "order(left, right)"), ("int8 -> bool", "bounded(x)"),
            ("?x + 1", "bounded(x)"), ("?x:bool || !?x", "flag(b)"), ("true", "trivial()"),
        ):
            with self.subTest(pattern=query):
                output = self.command("prove", "--find", query).stdout.decode()
                self.assertIn("  by " + expected + "\n", output)
                self.assertNotIn("unknown", output)
                if expected.startswith("order"):
                    self.assertIn("requires left < right", output)
                    self.assertIn("ensures left <= right", output)
        for query in ("?a <= ?a", "?x:bool == ?x", "unknown", "missing"):
            self.assertIn(b"No matching proved lemmas", self.command("prove", "--find", query).stdout)
        self.assertIn(b"search pattern", self.command("prove", "--find", " ", status=1).stderr)
        self.assertIn(b"search pattern", self.command("prove", "--find", "x" * 16385, status=1).stderr)
        self.assertIn(b"report mode", self.command("prove", "--show", "--find", "x", status=1).stderr)

    def test_finite_decisions_check_every_assignment(self):
        self.source("""
lemma and_commutes(uint8 x,uint8 y) ensures (x & y) == (y & x) {by decide}
lemma product(int8 x,int8 y) ensures (int)x * (int)y == (int)y * (int)x {by decide}
lemma wraps(wrap int8 x,wrap int8 y) ensures x*y==y*x {by decide}
lemma even(int8 x) ensures x % 2 >= 0 {by decide}
lemma quotient(int8 y) ensures y==0 || floordiv((int)y,(int)y)==1 {by decide}
lemma flip(bool x) ensures !x || x {by decide}
""")
        self.command("check", "-Werror")
        report = self.command("prove", "--show").stdout
        self.assertEqual(report.count(b"exhausted all 65536 inputs"), 3)
        self.assertEqual(report.count(b"exhausted all 256 inputs"), 2)
        self.assertEqual(report.count(b"exhausted all 2 inputs"), 1)
        self.assertIn(b"Discharged 6", report)

    def test_finite_decisions_report_failing_inputs_and_undefined_operations(self):
        cases = (
            ("bool x", "x", "x=false"),
            ("int8 x", "((int)x-1) != -129", "x=-128"),
            ("int8 x", "((int8)((int)x+1))>=x", "x=127"),
            ("int8 x,int8 y", "x*y==y*x", "x=64 y=2"),
            ("int8 x", "floordiv((int)x,(int)x)==1", "x=0"),
            ("uint8 x", "(x >> 8)==0", "x=0"),
        )
        for params, condition, example in cases:
            with self.subTest(condition=condition):
                self.source(f"lemma claim({params}) ensures {condition} {{by decide}}")
                report = self.command("prove", "--show", status=1).stdout
                self.assertIn(("Counterexample " + example).encode(), report)
                self.command("build", status=1)
                self.assertFalse((self.work / "main").exists())

    def test_step_limit_covers_the_whole_declaration(self):
        clause = "lemma same(int x) ensures x==x"
        self.source(clause + " steps(32) {by omega}")
        self.command("check")
        self.reject(clause + " ensures x==x steps(32) {by omega}", "proof budget exhausted")
        self.source(clause + " ensures x==x steps(100) {by omega}")
        self.command("check")
        self.assertIn(b"proof budget exhausted", self.command("check", "--proof-budget", "32", status=1).stderr)
        self.reject("lemma all(int8 x) ensures (int)x*(int)x>=0 steps(256) {by decide}", "proof budget exhausted")

    def test_cached_queries_expose_holes_without_authorizing_a_build(self):
        program = """
lemma good(int x,int y) requires x>y ensures x>=y {by omega}
lemma pending(int z) ensures z>=z {hole}
f(int x) {
    assert x==x by omega
    assert x>=x by hole
    return x
}
print(f(4))
"""
        self.source(program)
        query = "select function,kind,pending,tactic from proofs order by line"
        result = self.command("query", "--format", "json", query).stdout
        self.assertEqual(json.loads(result), [
            {"function": "good", "kind": "ensures", "pending": False, "tactic": "omega"},
            {"function": "pending", "kind": "ensures", "pending": True, "tactic": "hole"},
            {"function": "f", "kind": "assert", "pending": False, "tactic": "omega"},
            {"function": "f", "kind": "assert", "pending": True, "tactic": "hole"},
        ])
        self.assertEqual(self.command("query", "--format", "json", query).stdout, result)
        errors = self.command("query", "--format", "json", "select kind,line from diagnostics order by line").stdout
        self.assertEqual(json.loads(errors), [{"kind": "error", "line": 3}, {"kind": "error", "line": 6}])
        self.assertIn(b"proof hole", self.command("build", status=1).stderr)
        self.source(program.replace("{hole}", "{by omega}").replace("by hole", "by omega"))
        self.assertEqual(self.command("run").stdout, b"4\n")
        self.assertEqual(self.command("query", "--format", "json", "select * from proofs where pending").stdout, b"[]\n")
        self.source(program)
        self.assertIn(b"proof hole", self.command("run", status=1).stderr)

    def test_imported_lemma_dependencies_and_references(self):
        order = self.work / "order.q"
        order.write_text("lemma before(int a,int b) requires a<b ensures a<=b { by omega }\n")
        self.source("""
#from "order.q" import before
lemma weak(int x,int y) requires x<y ensures x<=y { by before(x,y) }
assert 1 < 2 by before(1,2)
print(3)
""")
        self.command("build", "-Werror", "-j4")
        self.assertEqual(self.command("run", "-Werror", "-j1").stdout, b"3\n")
        sql = "select name,kind,symbol,declaration from refs where name = 'before' order by kind"
        for args in [(), (), ("--no-cache",)]:
            rows = json.loads(self.command("query", "--format", "json", sql, *args).stdout)
            self.assertEqual([r["kind"] for r in rows], ["declaration", "import", "proof", "proof"])
            self.assertEqual(len({r["symbol"] for r in rows}), 1)
            self.assertEqual(len({r["declaration"] for r in rows}), 1)
        order.write_text("lemma before(int a,int b) requires a<b ensures a<=b { hole }\n")
        self.assertIn(b"proof hole", self.command("build", "-j4", status=1).stderr)
        sql = "select function from proofs where pending order by function"
        query = self.command("query", "--format", "json", sql).stdout
        self.assertEqual(len(json.loads(query)), 3)
        order.write_text("lemma before(int a,int b) requires a<b ensures a<=b { by linarith }\n")
        self.assertEqual(self.command("run", "-Werror").stdout, b"3\n")

    def test_qualified_and_private_lemmas(self):
        order = self.work / "order.q"
        order.write_text("""
private lemma hidden(int x) ensures x>=x {by omega}
lemma reflexive(int x) ensures x>=x {by hidden(x)}
""")
        include = '#import "order.q" as o\n'
        self.source(include + 'assert 1<=1 by o.reflexive(x=1)\nprint(4)')
        self.assertEqual(self.command("run", "-Werror").stdout, b"4\n")
        self.assertNotIn(b"hidden", self.command("prove", "--find", "hidden").stdout)
        for code, error in [
            (include + 'assert true by o.hidden(1)', "unknown lemma"),
            (include + 'assert true by o.reflexive', "expected a lemma call"),
            (include + 'assert true by reflexive(1)', "unknown lemma"),
            ('#from "order.q" import hidden\nprint(0)', "no public"),
            (include + 'lemma o() ensures true {by decide}', "conflicts with import"),
            ('#from "order.q" import reflexive\nlemma reflexive() ensures true {by decide}', "conflicts with import"),
        ]:
            with self.subTest(code=code):
                self.source(code)
                self.assertIn(error.encode(), self.command("check", status=1).stderr)

    def test_transitive_proof_imports_recheck_their_premises(self):
        core = self.work / "core.q"
        core.write_text("lemma above(int x) requires x>0 ensures x>=0 {by omega}\n")
        (self.work / "bridge.q").write_text("""
#import "core.q" as c
lemma positive(int x) requires x>0 ensures x>=0 {by c.above(x)}
""")
        self.source('#from "bridge.q" import positive\nassert true by positive(1)\nprint(1)')
        self.assertEqual(self.command("run", "-Werror").stdout, b"1\n")
        core.write_text("lemma above(int x) requires x>1 ensures x>=0 {by omega}\n")
        failure = self.command("build", "-j4", status=1).stderr
        self.assertIn(b"does not follow by above", failure)
        self.assertIn(b"bridge.q", failure)
        self.assertEqual(failure, self.command("build", "--no-cache", "-j1", status=1).stderr)

    def test_workspace_passes_the_selected_written_proof_budget(self):
        member = self.work / "apps" / "example"
        member.mkdir(parents=True)
        (member / "main.q").write_text("""
lemma commute(uint8 x,uint8 y) ensures (x & y) == (y & x) {by decide}
print(4)
""")
        self.command("build", "-j1")
        self.assertIn(b"cache hit", self.command("build", "apps/example", "--timings").stderr)
        for selection in [(), ("apps/example",)]:
            for steps in (0, 10000):
                error = self.command("build", *selection, "--proof-budget", str(steps), status=1).stderr
                self.assertIn(b"proof budget exhausted", error)
        self.command("build", "-j4", "--proof-budget", "1000000")
        hit = self.command("build", "apps/example", "--timings", "--proof-budget", "1000000")
        self.assertIn(b"cache hit", hit.stderr)
