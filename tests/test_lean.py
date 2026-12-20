import os
import re

from support import CompilerCase


IDENTITY = """int identity(int x) prove ensures result == old(x) { return x }
print(identity(4))
"""

BOUNDS = """calc(int x, int y) { return (int8)(x*y + (x-y) - -y) }
print(calc(-7,2), calc(9,-3))
"""


class Lean(CompilerCase):
    def export(self, *args):
        return self.command("lean", *args).stdout.decode()

    def reject(self, *args):
        return self.command("lean", *args, status=1, env=dict(os.environ, PATH="")).stderr.decode()

    def test_default_exports_self_contained_model(self):
        self.source(IDENTITY)
        result = self.export()
        self.assertTrue(result.startswith("import Std\n\nnamespace Quicksand\n"))
        self.assertEqual(result, self.export("--export"))
        self.assertIn('def target : String := "x86-64-v3"', result)
        self.assertRegex(result, r'def compilerImage : String := "[a-f0-9]{64}"')
        self.assertRegex(result, r'\("identity", "[a-f0-9]{64}"\)')
        self.assertIn("def fn_main_0_body : Routine", result)
        self.assertIn("def fn_identity_1_body : Routine", result)
        self.assertIn("def predicate_2_body : Routine", result)
        self.assertIn("⟨.claim 2,", result)
        self.assertIn("⟨.old ", result)
        self.assertRegex(result, r'fn_identity_1_ensures_\d+ : Prop := Holds model ')
        self.assertIn('"ensures", .predicate', result)
        self.assertNotRegex(result, r"\b(sorry|admit|axiom|native_decide)\b")
        self.assertEqual(set(self.work.iterdir()) - {self.work / "cache", self.work / "state"}, {self.path})

    def test_stale_model_never_silently_replaced(self):
        self.source(IDENTITY)
        self.assertIn("no cached Lean model", self.reject("--check"))
        self.export("--no-cache")
        self.assertIn("no cached Lean model", self.reject("--check"))
        original = self.export()
        self.assertIn("2 instances and 3 statements", self.export("--check"))
        for changed in (IDENTITY.replace("==", ">="), IDENTITY.replace("4", "6")):
            self.source(changed)
            self.assertIn("out of date", self.reject("--check"))
            self.assertIn("out of date", self.reject("--check"))
        self.source(IDENTITY)
        self.assertIn("matches", self.export("--check"))
        self.assertEqual(original, self.export("--no-cache"))
        self.assertIn("model cache", self.reject("--check", "--no-cache"))

    def test_target_specific_instances(self):
        self.source("print(42)")
        original = self.export()
        self.assertIn("no cached Lean model", self.reject("--target=v2", "--check"))
        model = self.export("--target=v2")
        self.assertNotEqual(model, original)
        self.assertIn('def target : String := "x86-64-v2"', model)
        self.assertIn("matches", self.export("--target=v2", "--check"))
        self.assertIn("matches", self.export("--check"))

    def test_cross_target_stamps(self):
        self.source("print(1)")
        for name, label in (("aarch64", "armv8.2-a"), ("riscv64", "rv64gc")):
            with self.subTest(name=name):
                target = "--target=" + name
                self.assertIn("no cached Lean model", self.reject(target, "--check"))
                self.assertIn(f'def target : String := "{label}"', self.export(target))
                self.assertIn("matches", self.export(target, "--check"))

    def test_select_reachable_instances(self):
        self.source("""nextValue(int x) { return x+1 }
helper(int x) { return nextValue(x) }
other(int y) { return y-1 }
print(helper(4), other(3))
""")
        named = self.export("helper")
        self.assertEqual(named, self.export("main.helper", "--file", "main.q"))
        self.assertIn("def fn_helper_0_body", named)
        self.assertIn("def fn_nextValue_1_body", named)
        self.assertNotIn("def fn_main_", named)
        self.assertNotIn("def fn_other_", named)
        self.assertIn("2 instances", self.export("helper", "--check"))
        self.assertIn("no cached Lean model", self.reject("--check"))
        self.source(self.path.read_text().replace("y-1", "y-2"))
        self.assertIn("matches", self.export("helper", "--check"))
        self.source(self.path.read_text().replace("x+1", "x+2"))
        self.assertIn("out of date", self.reject("helper", "--check"))

    def test_specializations_are_distinct(self):
        self.source("same(x) { return x }\nprint(same(1), same(true))")
        model = self.export("same")
        self.assertEqual(len(re.findall(r"def fn_same_\d+_body", model)), 2)
        self.assertIn("inputs := #[.bool]", model)
        self.assertIn("inputs := #[(.int 32 true false)]", model)
        self.assertIn("one unambiguous instance", self.reject("same", "--conform"))

    def test_binary_text_and_quotes_are_data(self):
        self.source('print("\\0#eval IO.println \\"hi\\" 🥝")')
        model = self.export()
        data = '\0#eval IO.println "hi" 🥝'.encode()
        self.assertIn("bytes := #[" + ",".join(map(str, data)) + "]", model)
        self.assertNotIn("#eval", model)

    def test_open_false_goal_is_never_a_theorem(self):
        self.source(IDENTITY.replace("==", ">"))
        result = self.export()
        self.assertRegex(result, r'def fn_identity_\d+_ensures_\d+_analysis : String := "false"')
        self.assertNotIn("theorem fn_identity_", result)
        self.assertIn("proof-only clause is false", self.reject("--conform"))

    def test_preserve_removed_checks_and_premises(self):
        self.source(BOUNDS)
        model = self.export()
        self.assertIn(".math .mul", model)
        self.assertIn(".math .sub", model)
        self.assertIn(".math .neg", model)
        self.assertIn(".convert (.int 32 true false) (.int 8 true false)", model)
        self.assertIn(".excludes .panic \"CastOutOfRange\"", model)
        self.assertIn("apply fitProduct h", model)
        self.assertEqual(model.count("from_ranges (bounds : Within model"), 6)
        self.assertEqual(model.count("apply byBounds bounds"), 6)
        self.assertIn("-7 ≤ Shape.read", model)
        self.assertIn("y ≤ 2", model)
        result = self.export("--assumptions")
        self.assertIn("6 conditional range proofs", result)
        self.assertIn("Open obligations", result)
        self.assertIn("operand bounds", result)
        self.assertIn("platform behavior", result)
        self.assertIn("io.write", result)

    def test_nonzero_premise_for_both_operators(self):
        self.source("""f(int n, int d) {
    if d == 0 { return 0 }
    return floordiv(n,d) + n%d
}
print(f(20,6), f(33,0))""")
        model = self.export()
        self.assertIn("exact nonzeroSafe (op := .floorDiv)", model)
        self.assertIn("exact nonzeroSafe (op := .mod)", model)
        self.assertEqual(model.count("Shape.read (.int 32 true false) y ≠ 0)"), 2)
        self.assertNotIn(".math .div ", model)
        self.assertIn("apply divisionSafe", model)

    def test_shift_bounds_preserve_width(self):
        self.source("""f(int64 x, int64 n) { return (x << n) + (x >> n) }
print(f(-42,3), f(121,5))""")
        model = self.export()
        self.assertIn("apply leftSafe (t := (.int 64 true false)", model)
        self.assertIn("3 ≤ y.bits.toNat ∧ y.bits.toNat ≤ 5", model)
        self.assertEqual(model.count("exact shiftSafe (op :="), 2)
        self.assertEqual(model.count("fun _ y => y.bits.toNat < 64"), 2)

    def test_capture_both_ordinary_contract_outcomes(self):
        self.source("""f(int x) requires x>0 ensures result>=0 { return x }
print(f(1))""")
        model = self.export()
        self.assertEqual(model.count("⟨.passed,"), 2)
        self.assertEqual(model.count("discharged by control flow"), 2)
        for name in ("PreconditionFailed", "PostconditionFailed"):
            match = re.search(rf'⟨.fail .*"{name}".*, 0, (\d+), 1⟩', model)
            self.assertIsNotNone(match)
            self.assertIn(f"⟨.passed, 0, {match[1]}, 1⟩", model)
        self.assertIn("Lean 4 executable", self.reject("--vacuity", "f"))

    def test_constant_conditions_are_preserved(self):
        self.source("assert 1==1")
        result = self.export()
        self.assertIn("⟨.passed,", result)
        self.assertIn("discharged by constant evaluation", result)
        self.source("print(1)")
        self.assertIn("No conditions", self.export("--vacuity"))

    def test_main_and_named_modes_validate_before_running(self):
        self.source("print(0)")
        self.assertIn("one Lean operation", self.reject("--check", "--conform"))
        self.assertIn("no concrete function instance", self.reject("bogus"))
        self.assertIn("Lean 4 executable", self.reject("--conform"))
        self.source('test "works" { assert true }')
        self.assertIn("def fn_works_", self.export())
        self.assertIn("requires main", self.reject("--conform"))
        self.source("int f(int x) prove requires x>0 { return x }\nprint(f(1))")
        self.assertIn("proof-only precondition", self.reject("--conform", "f"))

    def test_unmodeled_operations_are_rejected(self):
        for source, message in (
            ("atomic int k\nprint(k.load())", "does not model this operation"),
            ("print(1.0)", "does not model type 'double'"),
            ("f() heap(0, static) { return 1 }\nprint(f())", "explicit resource limits"),
            ("int panic f(int x) { if x==0 {return 1};return f(x-1) }\nprint(f(4))", "nonrecursive"),
        ):
            with self.subTest(source=source):
                self.source(source)
                self.assertIn(message, self.reject("--export"))
                self.assertIn(message, self.reject("--check"))

    def test_generated_argument_validation(self):
        self.source('f(str s) { return s.len() }\nprint(f("abc"))')
        self.assertIn("generates integer and boolean inputs", self.reject("f", "--conform"))
        self.source("f(int x) { return 1.0 }\nprint(f(1))")
        self.assertIn("integer, boolean or void result", self.reject("f", "--conform"))
