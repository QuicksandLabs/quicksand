import unittest
from verification.principal_inventory import parse_report, compare


class PrincipalInventoryTests(unittest.TestCase):
    def test_identities_distinguish_instantiations_and_context(self):
        report = """pick: checked result int
  inference instance: source.q:2:1\tpick(int)\tbudget=Fuel
  inference gap: example gap
pick: algebraic result bool
  inference instance: source.q:2:1\tpick(bool)\t
declared: checked result int
  inference instance: source.q:4:1\tdeclared(int)\t
  inference gap: explicitly declared result, not inferred
"""
        parsed = parse_report(report, "case", lambda text: text)
        self.assertEqual([row["status"] for row in parsed], ["fallback", "algebraic", "declared"])
        self.assertEqual(len({row["identity"] for row in parsed}), 3)
        with self.assertRaises(ValueError):
            parse_report("pick: checked result int\n", "case", lambda text: text)

    def test_baseline_flags_disappeared_and_new_fallbacks_separately(self):
        def row(identity, status, gap=None):
            return {"case": "x", "identity": identity, "status": status, "result": "int", "gap": gap}
        before = {"instances": [row("gone", "algebraic"), row("new-gap", "algebraic"),
                                row("fixed", "fallback","old"), row("changed-gap", "fallback","old")],
                  "failures": []}
        after = {"instances": [row("new-gap", "fallback","new"),row("fixed", "algebraic"),
                               row("changed-gap","fallback","different")],
                 "failures": []}
        delta = compare(before, after)
        self.assertEqual([r["identity"] for r in delta["missing_instances"]], ["gone"])
        self.assertEqual([r["identity"] for r in delta["new_fallbacks"]], ["new-gap"])
        self.assertEqual([r["identity"] for r in delta["resolved_fallbacks"]],["fixed"])
        self.assertEqual([r["identity"] for r in delta["changed_gap_reasons"]],["changed-gap"])
