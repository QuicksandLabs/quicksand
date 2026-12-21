from support import CompilerCase


class PrincipalInference(CompilerCase):
    def report(self, source, name, status=0):
        self.source(source)
        return self.command("lower", "--principal", name, status=status)

    def test_uncalled_function_keeps_both_branch_bounds(self):
        out = self.report("choose(flag, left, right) { return left if flag else right }", "choose").stdout
        self.assertEqual(out, b"choose(flag: t0, left: t1, right: t2) -> t3\n"
                              b"  t0 <: bool\n  t1 <: t3\n  t2 <: t3\n")
        self.assertEqual(out, self.command("lower", "--principal", "choose", "--no-cache", "-j4").stdout)

    def test_readonly_members_of_one_parameter_are_combined(self):
        out = self.report("choose(flag, row) { return row.id if flag else row.code }", "choose").stdout
        self.assertIn(b"t1 <: {id: t2}\n", out)
        self.assertIn(b"t1 <: {code: t3}\n", out)
        self.assertIn(b"t2 <: t4\n", out)
        self.assertIn(b"t3 <: t4\n", out)

    def test_callable_requirements_propagate_back_through_a_join(self):
        out = self.report("apply_either(flag, f, g, arg) { return (f if flag else g)(arg) }",
                          "apply_either").stdout
        self.assertIn(b"t1 <: (t3) -> t5\n", out)
        self.assertIn(b"t2 <: (t3) -> t5\n", out)

    def test_incompatible_lower_and_upper_bounds_are_rejected(self):
        result = self.report("bad(flag, f, arg) { return (f if flag else false)(arg) }", "bad", 1)
        self.assertIn(b"incompatible types in principal inference", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_reports_outside_subset_are_not_silently_inferred(self):
        failure = self.report("increment(x) { return x + 1 }", "increment", 1)
        self.assertIn(b"this expression in principal inference", failure.stderr)
        self.output("increment(x) { return x + 1 }\nprint(increment(4))", "5\n")
