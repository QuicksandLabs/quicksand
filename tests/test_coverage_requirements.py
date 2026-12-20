import json

from support import CompilerCase


class CoverageRequirements(CompilerCase):
    def report(self, *flags, status=0):
        result = self.command("cover", "--format=json", *flags, status=status)
        data = json.loads(result.stdout)
        return data, result.stderr

    def requirements(self, data):
        return [r for r in data["coverage"] if r["required"]]

    def test_one_success_satisfies_every_visit_to_the_same_site(self):
        self.source("""test "first" {
    for i in 0..9 {
        sometimes(i == 4)
    }
}
""")
        for flags in [(), (), ("--no-cache",)]:
            run = self.command("test", *flags)
            self.assertEqual(run.stdout, b"PASS first\n")
            self.assertEqual(run.stderr, b"")
        report, _ = self.report()
        rows = self.requirements(report)
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["hits"], 1)
        self.assertEqual(rows[0]["witness"], "main.q::test:first")
        other = [r for r in report["coverage"] if r["kind"] == "requirement" and not r["required"]]
        self.assertEqual([r["hits"] for r in other], [9])

    def test_false_requirement_cannot_be_satisfied_by_a_different_site(self):
        self.source("""test "first" { sometimes(true) }
test "second" { sometimes(false) }
""")
        self.command("check")
        for flags in [(), (), ("--no-cache",)]:
            result = self.command("test", *flags, status=1)
            self.assertIn(b"main.q:2:", result.stderr)
            self.assertIn(b"required coverage is proven unreachable", result.stderr)
        report, diagnostic = self.report(status=1)
        self.assertIn(b"required coverage is proven unreachable", diagnostic)
        rows = {r["name"]: r for r in self.requirements(report)}
        self.assertEqual(rows["first"]["hits"], 1)
        self.assertEqual(rows["second"]["hits"], 0)
        self.assertEqual(rows["second"]["proof"], "unreachable")
        sql = "select name,hits from coverage where required order by name"
        got = self.command("query", "--format=json", sql)
        self.assertEqual(json.loads(got.stdout), [{"name": "first", "hits": 1}, {"name": "second", "hits": 0}])

    def test_unvisited_requirement_is_registered(self):
        self.source("""test "quiet" {
    for i in 1..0 { sometimes(i == 5) }
}
""")
        self.command("test", status=1)
        report, _ = self.report(status=1)
        self.assertEqual([r["hits"] for r in self.requirements(report)], [0])

    def test_same_line_requirements_have_distinct_witnesses(self):
        self.source('test "one line" { sometimes(true); sometimes(false) }\n')
        failure = self.command("test", status=1)
        self.assertEqual(failure.stderr.count(b"required coverage"), 1)
        report, _ = self.report(status=1)
        rows = self.requirements(report)
        self.assertEqual([r["hits"] for r in rows], [1, 0])
        self.assertNotEqual(rows[0]["column"], rows[1]["column"])

    def test_adjacent_entries_remain_independent_across_storage_boundaries(self):
        lines = ["sometimes(true)"] * 67
        for index in [0, 6, 7, 31, 63, 66]:
            lines[index] = "sometimes(false)"
        self.source('test "packed" {\n' + "\n".join(lines) + "\n}\n")
        failure = self.command("test", status=1)
        self.assertEqual(failure.stderr.count(b"required coverage"), 6)
        report, _ = self.report(status=1)
        self.assertEqual([r["hits"] for r in self.requirements(report)],
                         [int("true" in line) for line in lines])

    def test_cached_executable_requires_a_new_witness_each_run(self):
        self.source("""test "input" {
    match read_line(stdin, max=8) {
        ok(_) => { sometimes(true) }
        err(TooLong _) => assert false
        none => assert true
    }
}
""")
        for _ in range(2):
            self.command("test", stdin=b"yes\n")
            failed = self.command("test", status=1)
            self.assertIn(b"missing required coverage witness", failed.stderr)
            self.assertNotIn(b"unreachable", failed.stderr)
        report, _ = self.report(status=1)
        self.assertIsNone(self.requirements(report)[0]["proof"])
        failed = self.command("test", status=1, stdin=b"too much input\n")
        self.assertIn(b"FAIL", failed.stderr + failed.stdout)
        self.assertNotIn(b"missing required coverage witness", failed.stderr)

    def test_notebook_stops_before_main_on_unmet_requirement(self):
        book = self.work / "incomplete.q.md"
        book.write_text('''```q cell observe
test "seen" { sometimes(false) }
```
```q cell main
print("not reached")
```
''')
        for flags in [(), ("--fresh",), ("--no-cache",)]:
            failure = self.command("notebook", "run", book, *flags, status=1)
            self.assertIn(b"incomplete.q.md:2:", failure.stderr)
            self.assertNotIn(b"not reached", failure.stdout)

    def test_cpu_dispatch_merges_witnesses_for_the_same_site(self):
        self.source("""test "counter" (dispatch = all_variants) {
    sometimes(target.vector.bytes == 16)
}
""")
        self.command("test")
        report, _ = self.report()
        rows = self.requirements(report)
        self.assertEqual(len(rows), 4)
        self.assertEqual(sum(r["hits"] is None for r in rows), report["skipped"])
        self.assertEqual(next(r["hits"] for r in rows if r["context"] == "target=default"), 1)
        self.command("test", "--target=v1")

    def test_unrolling_and_interleaving_keep_source_site_identity(self):
        for loop in ["unroll(3) for i in 0..6", "interleave(2) for i in [0, 1, 2, 3, 4, 5, 6]"]:
            with self.subTest(loop=loop):
                self.source('test "expanded" { ' + loop + ' { sometimes(i==2); sometimes(i>=4) } }\n')
                self.command("test")
                report, _ = self.report()
                self.assertEqual([r["hits"] for r in self.requirements(report)], [1, 3])

    def test_ordinary_declarations_can_still_use_the_name(self):
        self.source("""sometimes(bool p) { print(p) }
test "ordinary" { sometimes(false) }
sometimes(true)
""")
        self.assertEqual(self.command("test").stdout, b"false\nPASS ordinary\n")
        self.assertEqual(self.command("run").stdout, b"true\n")
        self.assertEqual(self.requirements(self.report()[0]), [])

    def test_missing_witness_does_not_leak_across_builds(self):
        self.source('test "changed" { sometimes(true) }\n')
        self.report()
        self.command("test")
        self.source('test "changed" { sometimes(false) }\n')
        self.command("test", status=1)
        self.report(status=1)
        self.command("cache", "clean")
        self.command("test", status=1)
        self.source('test "changed" { sometimes(true) }\n')
        self.command("test")

    def test_non_selected_examples_are_not_obligations(self):
        self.source("""f() { return true }
example "omitted" { sometimes(false) }
test "selected" { sometimes(f()) }
""")
        self.command("test")
        self.command("test", "--examples", status=1)
        selected, _ = self.report()
        all_cases, _ = self.report("--examples", status=1)
        self.assertEqual(len(self.requirements(selected)), 1)
        self.assertEqual(len(self.requirements(all_cases)), 2)

    def test_finite_payload_variants_compare_tags(self):
        self.source("""union Mode { Empty(); Ready(int x); Label(str s) }
pick(int n) {
    if n == 0 { return Empty() }
    if n == 1 { return Ready(9) }
    return Label("text")
}
test "mode" {
    for i in 0..3 {
        chosen = pick(i)
        every mode in variants(Mode): sometimes(chosen == mode)
    }
}
""")
        self.command("check")
        self.command("test")
        report, _ = self.report()
        rows = {r["outcome"]: r["hits"] for r in self.requirements(report)}
        self.assertEqual(rows, {"true Empty": 1, "true Ready": 1, "true Label": 2})
        self.command("fmt")
        self.command("test")

    def test_new_variant_immediately_introduces_a_required_witness(self):
        program = """union Mode { Empty(); Ready(int x) }
pick(int n) {
    if n == 0 { return Empty() }
    return Ready(9)
}
test "mode" {
    for i in 0..1 {
        chosen = pick(i)
        every mode in variants(Mode):
            sometimes(mode == chosen)
    }
}
"""
        self.source(program)
        self.command("test")
        self.source(program.replace("Ready(int x)", "Ready(int x); Other()"))
        failure = self.command("test", status=1)
        self.assertIn(b"for variant Other", failure.stderr)
        self.assertNotIn(b"for variant Ready", failure.stderr)
        report, diagnostic = self.report(status=1)
        self.assertIn(b"for variant Other", diagnostic)
        self.assertEqual(len(self.requirements(report)), 3)

    def test_imported_variants_respect_visibility_and_short_circuiting(self):
        library = self.work / "types.q"
        source = """union Mode { Empty(); Ready(int n) }
pick(int i) { if i == 0 { return Empty() }; return Ready(4) }
"""
        library.write_text(source)
        self.source("""#import "types.q" as t
test "tag" {
    for i in 0..2 {
        x = t.pick(i)
        every m in variants(t.Mode): sometimes(x != m && i != 2)
    }
}
""")
        self.command("test")
        report, _ = self.report()
        self.assertEqual([r["hits"] for r in self.requirements(report)], [1, 1])
        self.assertIn(b"every m in variants(t.Mode)", self.command("explicit", "--level=1").stdout)
        for flags in [(), ("--no-update",), ("--no-cache",)]:
            result = self.command("query", "--format=json", *flags, "select name from tests")
            self.assertEqual(json.loads(result.stdout), [{"name": "tag"}])
        library.write_text(source.replace("Empty();", "private Empty();"))
        self.assertIn(b"private variants", self.command("test", status=1).stderr)
        library.write_text("private " + source)
        self.assertIn(b"visible tagged union", self.command("test", status=1).stderr)

    def test_private_variants_can_be_observed_in_the_declaring_module(self):
        self.source("""union Mode { private A(); B() }
test "private" {
    for i in 0..1 {
        v = A() if i == 0 else B()
        every m in variants(Mode): sometimes(v == m)
    }
}
""")
        self.command("test")
        report, _ = self.report()
        self.assertEqual([r["hits"] for r in self.requirements(report)], [1, 1])

    def test_projections_cannot_add_effects_or_unbounded_loops(self):
        source = """near(int n) { return n < 3 }
project(int x) { return near(x) }
test "projection" { for i in 0..4 { sometimes(project(i)) } }
"""
        self.source(source)
        self.command("test")
        self.assertEqual(self.requirements(self.report()[0])[0]["hits"], 3)
        for prefix in ["print(n)", "while n == 2 { print(n) }", "while n == 1 { _ = n }"]:
            with self.subTest(prefix=prefix):
                self.source(source.replace("return n", prefix + "; return n", 1))
                for command in ["check", "test", "cover"]:
                    self.assertIn(b"pure, total", self.command(command, status=1).stderr)

    def test_integrity_label_allows_boolean_outcome_without_retaining_data(self):
        self.source("""test "label" {
    match read_line(stdin, max=8) {
        ok(line) => { sometimes(line.len() == 7) }
        err(TooLong _) => assert false
        none => assert true
    }
}
""")
        self.command("check")
        self.command("test", stdin=b"example\n")
        result = self.command("cover", "--format=json", stdin=b"example\n")
        self.assertEqual(self.requirements(json.loads(result.stdout))[0]["hits"], 1)
        self.assertNotIn(b"example", result.stdout)
        self.assertIn(b"missing required coverage witness", self.command("test", stdin=b"x\n", status=1).stderr)

    def test_diagnostics_on_invalid_expressions_in_all_modes(self):
        for statement, message in [
            ("sometimes()", "one positional argument"),
            ("sometimes(true, false)", "one positional argument"),
            ("sometimes(1)", "condition requires bool"),
            ("sometimes(rand() == 0)", "pure, total"),
            ("every i in 1..5: sometimes(i == 0)", "bounded variants"),
            ("every v in variants(int): sometimes(v == 1)", "tagged union"),
            ("every v in variants(Choice): sometimes(true)", "must compare"),
            ("every v in variants(Choice): sometimes(v == v)", "tagged union value"),
            ("v = A(); every v in variants(Choice): sometimes(v == A())", "ambiguous coverage member"),
            ("every v in variants(Choice): sometimes(v < A())", "with == or !="),
            ("every v in variants(Choice): sometimes(v == 2)", "Choice"),
            ("some v in variants(Choice): sometimes(v == A())", "requires every"),
        ]:
            with self.subTest(statement=statement):
                self.source('union Choice { A(); B() }\ntest "bad" { ' + statement + " }\nprint(8)\n")
                for command in ["check", "test", "build", "cover"]:
                    result = self.command(command, status=1)
                    self.assertIn(message, result.stderr.decode())
        self.reject("sometimes(true)", "requires a test")
