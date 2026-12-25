from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from verification.run import claim_cache_command, native_claim_cache_available, commands, main, run_checked_command, run_command, verified
from verification.proof_cache import ProofCache, local_sources
from verification.value_inventory import inventory, OWNERSHIP_TOKENS
from verification.final_bytes import source_literal, source_arithmetic, source_identity, source_increment, source_binary_sum, source_binary_operation, source_choose, fixture, changed, model_environment, proof_batches, prove_batch, MODEL, LEAN_COMMIT


class Verification(unittest.TestCase):
    def test_native_claim_cache_only_changes_multi_property_commands(self):
        path=Path("/scratch/proof-claims")
        single=["esbmc","tests/verification/heap.c"]
        multiple=["esbmc","--multi-property","tests/verification/argument_packets.c"]
        lean=["lean","tests/verification/Arithmetic.lean"]
        self.assertEqual(claim_cache_command(single,path),single)
        self.assertEqual(claim_cache_command(lean,path,True),lean)
        self.assertEqual(claim_cache_command(multiple,path),multiple+["--proof-cache",str(path)])
        self.assertEqual(claim_cache_command(multiple,path,True),
                         multiple+["--proof-cache",str(path),"--proof-cache-verify"])
        with patch("verification.run.subprocess.check_output",return_value="--proof-cache <dir>"):
            self.assertTrue(native_claim_cache_available())
            self.assertFalse(native_claim_cache_available(True))

    def test_choose_source_witness_and_certificate(self):
        source=b"noinline choose(int x, int y) { return x if x<y else y }\nmain() { return choose(42,17) }\n"
        self.assertEqual(source_choose(source),(42,17))
        self.assertEqual(source_choose(source.replace(b"42,17",b"0,17")),(0,17))
        self.assertEqual(source_choose(source.replace(b"42,17",b"-2147483648,2147483647")),(-2147483648,2147483647))
        for invalid in (source.replace(b"42,17",b"2147483648,17"),source.replace(b"x<y",b"x>y"),
                        source.replace(b"42,17",b"-2147483649,17"),
                        source.replace(b"42,17",b"-0,17"),source+b"print(1)\n"):
            with self.assertRaises(ValueError):
                source_choose(invalid)
        term=fixture(bytes([0,255,42]),(42,17),True,"minimum",source,("choose",))
        self.assertIn("ChooseProgramTheorem",term)
        self.assertIn("checkedChooseProgram minimum_checked",term)

    def test_value_inventory_ignores_comments_and_literals(self):
        from tempfile import TemporaryDirectory
        with TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "src").mkdir()
            (root / "runtime").mkdir()
            (root / "src" / "layout.h").write_text('/* Value */ #define SIZE SLOT_SIZE\n')
            (root / "runtime" / "types.c").write_text('Value x; const char *s="Value SLOT_SIZE"; // Value\n')
            report = inventory(root)
            self.assertEqual(report["totals"], {"Value": 1, "SLOT_SIZE": 1})
            (root / "src" / "layout.h").write_text('#define SIZE 8\n')
            (root / "runtime" / "types.c").write_text('uint64_t x;')
            self.assertEqual(inventory(root)["totals"], {"Value": 0, "SLOT_SIZE": 0})

    def test_ownership_inventory_counts_runtime_operations(self):
        from tempfile import TemporaryDirectory
        with TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "runtime").mkdir()
            (root / "runtime" / "refs.c").write_text('/* retain_reference */ drop_reference(p); retain_reference(p); "exclusive_owner";\n')
            report = inventory(root, OWNERSHIP_TOKENS)
            self.assertEqual(report["totals"], {"retain_reference": 1, "drop_reference": 1, "exclusive_owner": 0, "reference_count": 0, "SHARED_REFERENCES": 0})

    def test_binary_sum_source_witness_and_certificate(self):
        source=b"noinline sum_two(int x, int y) { return x+y }\nmain() { return sum_two(40,2) }\n"
        self.assertEqual(source_binary_sum(source),(40,2))
        self.assertEqual(source_binary_sum(source.replace(b"40,2",b"0,-1")),(0,-1))
        self.assertEqual(source_binary_sum(source.replace(b"40,2",b"-2147483648,2147483647")),(-2147483648,2147483647))
        for invalid in (source.replace(b"40,2",b"2147483647,1"),source.replace(b"x+y",b"x-y"),
                        source.replace(b"40,2",b"-2147483648,-1"),source.replace(b"40,2",b"-0,2"),source+b"print(1)\n"):
            with self.assertRaises(ValueError):
                source_binary_sum(invalid)
        term=fixture(bytes([0,255,42]),(40,2),True,"binary_sum",source,("binary_sum",))
        self.assertIn("SignedBinarySumProgramTheorem",term)
        self.assertIn("checkedSignedBinarySumProgram binary_sum_checked",term)

    def test_signed_difference_and_product_source_witnesses(self):
        for kind, name, operator, operation, overflow in (
            ("binary_difference", "difference", "-", "sub", "2147483647,-1"),
            ("binary_product", "product", "*", "mul", "46341,46341"),
        ):
            source=f"noinline {name}(int x, int y) {{ return x{operator}y }}\nmain() {{ return {name}(-6,7) }}\n".encode()
            self.assertEqual(source_binary_operation(source,kind),(-6,7))
            self.assertEqual(source_binary_operation(source.replace(b"-6,7",b"0,-1"),kind),(0,-1))
            for invalid in (source.replace(b"-6,7",overflow.encode()), source.replace(b"-6,7",b"-0,7"),
                            source.replace(f"x{operator}y".encode(),b"x+y"),source+b"print(1)\n"):
                with self.assertRaises(ValueError):
                    source_binary_operation(invalid,kind)
            term=fixture(bytes([0,255,42]),(-6,7),True,"arith",source,(kind,))
            self.assertIn(f"SignedArithmeticProgramTheorem .{operation}",term)
            self.assertIn("checkedSignedArithmeticProgram arith_checked",term)

    def test_increment_source_witness_and_certificate(self):
        source = b"noinline inc(int x) { return x+1 }\nmain() { return inc(41) }\n"
        self.assertEqual(source_increment(source),41)
        for invalid in (source.replace(b"41",b"2147483647"),source.replace(b"x+1",b"x+2"),
                        source.replace(b"41",b"-1"),source+b"print(1)\n"):
            with self.assertRaises(ValueError):
                source_increment(invalid)
        term=fixture(bytes([0,255,42]),41,True,"increment",source,("increment",))
        self.assertIn("IncrementProgramTheorem",term)
        self.assertIn("checkedIncrementProgram increment_checked",term)

    def test_identity_source_witness_and_certificate(self):
        source = b"noinline id(int x) { return x }\nmain() { return id(42) }\n"
        self.assertEqual(source_identity(source), 42)
        self.assertEqual(source_identity(source[:-1]), 42)
        for invalid in (source.replace(b"42", b"0"), source.replace(b"42", b"-1"),
                        source.replace(b"42", b"042"), source.replace(b"42", b"2147483648"),
                        source.replace(b"return x", b"return 7"), source+b"print(42)\n"):
            with self.assertRaises(ValueError):
                source_identity(invalid)
        term = fixture(bytes([0,255,42]),42,True,"identity",source,("identity",))
        self.assertIn("checkIdentity",term)
        self.assertIn("IdentityProgramTheorem",term)
        self.assertIn("checkedIdentityProgram identity_checked",term)
        self.assertIn("example : checkIdentity",fixture(bytes([0]),42,False,"rejected",source,("identity",)))

    def test_final_check_only_canonical_literal_main(self):
        for n in (-2147483648, -1, 0, 127, 128, 255, 2147483647):
            source = f"main() {{ return {n} }}\n".encode()
            self.assertEqual(source_literal(source), n)
        for source in (b"main() {return 42}", b"main() { return 42 }\nprint(1)",
                       b"main() { return 2147483648 }", b"main() { return -2147483649 }",
                       b"main() { return 01 }", b"main() { return 4+2 }"):
            with self.assertRaises(ValueError):
                source_literal(source)

    def test_closed_arithmetic_source_and_witness(self):
        source = b"main() { return (2 + (3 * 4)) }\n"
        expr, value = source_arithmetic(source)
        self.assertEqual((expr, value), (("add", 2, ("mul", 3, 4)), 14))
        term = fixture(bytes((0, 255, 42)), value, True, "arithmetic", source, expr)
        self.assertIn("checkArithmetic [109#8", term)
        self.assertIn("ClosedIntExpr.mul (ClosedIntExpr.literal (3)) (ClosedIntExpr.literal (4))", term)
        self.assertIn("checkedArithmeticProgram arithmetic_checked", term)
        for invalid in (b"main() { return (2147483647 + 1) }",
                        b"main() { return ((2147483647 + 1) - 1) }",
                        b"main() { return (4 / 2) }", b"main() { return (4+2) }",
                        b"main() { return (1 + -0) }", source + b"print(1)"):
            with self.assertRaises(ValueError):
                source_arithmetic(invalid)

    def test_final_check_requires_pinned_fresh_model(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            model = root / "x86-model"
            for package in ("x86/lean", "x86-user/lean", "x86-demo"):
                (model / package / ".lake/build/lib/lean").mkdir(parents=True)
            lean = root / "tools/lean"
            version = f"Lean (version 4.33.1, commit {LEAN_COMMIT}, Release)"
            with patch("verification.final_bytes.run", side_effect=[MODEL, "", version, "", ""]) as runner:
                env = model_environment(model, lean, root)
                self.assertIn(str(model / "x86/lean/.lake/build/lib/lean"), env["LEAN_PATH"])
                for call in runner.call_args_list[-2:]:
                    self.assertIn("--no-build", call.args[0])
                    self.assertIn("--no-cache", call.args[0])
                self.assertEqual(runner.call_count, 5)
            with patch("verification.final_bytes.run", side_effect=[MODEL, "", version,
                       RuntimeError("stale build")]):
                with self.assertRaisesRegex(RuntimeError, "stale build"):
                    model_environment(model, lean, root)
            with patch("verification.final_bytes.run", side_effect=[MODEL, "", "Lean (version 4.33.1,)"]):
                with self.assertRaisesRegex(ValueError, "pinned Lean"):
                    model_environment(model, lean, root)

    def test_final_check_embeds_exact_bytes_and_source(self):
        data = bytes((0, 255, 42))
        source = b"main() { return 42 }\n"
        term = fixture(data, 42, True, "image", source)
        self.assertIn("[0#8, 255#8, 42#8]", term)
        self.assertIn("checkSource [109#8, 97#8", term)
        self.assertIn("checkedLiteralProgram image_checked", term)
        self.assertIn("image (42) = true := by decide +kernel", term)
        self.assertIn("check image 43#8 = false", fixture(data, 43, False, "image"))
        self.assertEqual(changed(data, 1, 9), bytes((0, 9, 42)))
        self.assertEqual(data, bytes((0, 255, 42)))
        with self.assertRaises(ValueError):
            fixture(bytes(4097), 0, False, "image")

    def test_rattle_batches_preserve_all_exact_byte_checks(self):
        trials = [(b"abc", 1, True, "one", b"main() { return 1 }\n"),
                  (b"def", 2, False, "bad", None),
                  (b"ghi", 3, True, "three", b"main() { return 3 }\n")]
        self.assertEqual(proof_batches(trials, 2), [trials[:2], trials[2:]])
        with self.assertRaises(ValueError):
            proof_batches(trials, 0)
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            expected = ["'one_execution' depends on axioms: [propext, Classical.choice, Quot.sound]",
                        "'three_execution' depends on axioms: [propext, Classical.choice, Quot.sound]"]
            with patch("verification.final_bytes.run", return_value="\n".join(expected)) as runner:
                reports = prove_batch(trials, "lean", work, {})
                self.assertEqual(len(reports), 3)
                self.assertEqual(runner.call_count, 1)
                source = (work / "one.lean").read_text()
                self.assertEqual(source.count("import RattleArithmetic"), 1)
                self.assertEqual(source.count("by decide +kernel"), 3)
                self.assertIn("[97#8, 98#8, 99#8]", source)
                self.assertIn("[100#8, 101#8, 102#8]", source)
                self.assertIn("[103#8, 104#8, 105#8]", source)
            for wrong in (expected[:1], expected + ["extra axiom"], expected[::-1]):
                with patch("verification.final_bytes.run", return_value="\n".join(wrong)):
                    with self.assertRaisesRegex(RuntimeError, "unexpected theorem assumptions"):
                        prove_batch(trials, "lean", work, {})
            with self.assertRaisesRegex(ValueError, "duplicate proof name"):
                prove_batch([trials[0], trials[0]], "lean", work, {})
            with patch("verification.final_bytes.run", return_value=expected[0]):
                cert = work / "certificate.lean"
                prove_batch(trials[:1], "lean", work, {}, cert, "x86-64-v1")
                self.assertEqual(cert.read_bytes(), (work / "one.lean").read_bytes())

    def test_rattle_certificate_replay_binds_exact_profile_source_binary_and_checker(self):
        pair = [(b"abc", 42, True, "pair", b"main() { return 42 }\n")]
        axioms = "'pair_execution' depends on axioms: [propext, Classical.choice, Quot.sound]"
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            cert = work / "v1.lean"
            with patch("verification.final_bytes.run", return_value=axioms) as runner:
                with self.assertRaisesRegex(ValueError, "explicit requested profile"):
                    prove_batch(pair, "lean", work, {}, cert)
                prove_batch(pair, "lean", work, {}, cert, "x86-64-v1")
                self.assertEqual(runner.call_count, 1)
                self.assertIn(b"Requested profile: x86-64-v1", cert.read_bytes())
                for proposal, profile in (
                    (pair, "x86-64-v2"),
                    ([(b"abd", *pair[0][1:])], "x86-64-v1"),
                    ([(*pair[0][:4], b"main() { return 42 }")], "x86-64-v1"),
                ):
                    with self.subTest(profile=profile, proposal=proposal), self.assertRaisesRegex(ValueError, "stale or mismatched"):
                        prove_batch(proposal, "lean", work, {}, profile=profile, replay=cert)
                with patch("verification.final_bytes.MODEL", "changed"):
                    with self.assertRaisesRegex(ValueError, "stale or mismatched"):
                        prove_batch(pair, "lean", work, {}, profile="x86-64-v1", replay=cert)
                self.assertEqual(runner.call_count, 1)
                prove_batch(pair, "lean", work, {}, profile="x86-64-v1", replay=cert)
                self.assertEqual(runner.call_count, 2)
                fresh = work / "v2.lean"
                prove_batch(pair, "lean", work, {}, fresh, "x86-64-v2")
                self.assertNotEqual(fresh.read_bytes(), cert.read_bytes())
                prove_batch(pair, "lean", work, {}, profile="x86-64-v2", replay=fresh)
                self.assertEqual(runner.call_count, 4)

    def test_wp_requires_all_functions_and_all_goals(self):
        functions = ("write_encoded32", "put_displacement32", "put_relative32")
        annotations = "".join(f"[rte:annot] annotating function {f}\n" for f in functions)
        closed = "[wp] Proved goals:  135 / 135\n"
        self.assertTrue(verified("wp", annotations + closed))
        for report in (closed, "", annotations, annotations + "Warning: missing spec\n" + closed,
                       annotations + "[wp] Proved goals: 74 / 77\n", annotations + "[wp] Proved goals: 0 / 0\n"):
            self.assertFalse(verified("wp", report))

    def test_eva_includes_production_replacement_boundaries(self):
        for large in (False, True):
            relocation, replacement, repetition = commands("eva", large)
            self.assertEqual(relocation[-1], "tests/verification/relocation.c")
            self.assertEqual(replacement[-1], "tests/verification/text_replace_contract.c")
            self.assertIn("-warn-unsigned-overflow", replacement)
            self.assertEqual(repetition[-1], "tests/verification/text_repeat_contract.c")
            self.assertIn("-warn-unsigned-overflow", repetition)

    def test_eva_requires_checked_preconditions(self):
        line = "  0 alarms generated by the analysis.\n"
        all_valid = "  100% of the logical properties reached have been proven.\n"
        self.assertTrue(verified("eva", line + all_valid))
        for bad in (line, all_valid, line.replace("0", "10") + all_valid,
                    line + "precondition got status unknown\n" + all_valid):
            self.assertFalse(verified("eva", bad))

    def test_esbmc_requires_nonempty_completed_run(self):
        ok = "** 0 of 45 properties failed, 45 passed\nVERIFICATION SUCCESSFUL\n"
        self.assertTrue(verified("esbmc", ok))
        for bad in ("", "VERIFICATION SUCCESSFUL\n", ok.replace("45 passed", "40 passed"),
                    ok.replace("45", "0"), ok.replace("SUCCESSFUL", "FAILED")):
            self.assertFalse(verified("esbmc", bad))

    def test_esbmc_covers_the_whole_window(self):
        for large in (False, True):
            all_commands = list(commands("esbmc", large))
            direct_arrays = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/direct_array.c"]
            self.assertEqual(len(direct_arrays), 5)
            for width, command in zip((0, 1, 2, 4, 8), direct_arrays):
                self.assertIn(f"DIRECT_WIDTH={width}", command)
                self.assertIn("--unsigned-overflow-check", command)
            view_types = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_view_types.c"]
            self.assertEqual(len(view_types), 1)
            view_lists = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_view_list_layout.c"]
            self.assertEqual(len(view_lists), 1)
            self.assertIn("--unsigned-overflow-check", view_lists[0])
            view_ownership = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_view_list_ownership.c"]
            self.assertEqual(len(view_ownership), 1)
            self.assertIn(f"VIEW_OWNERSHIP_STEPS={8 if large else 6}", view_ownership[0])
            unique_ownership = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/unique_packed_ownership.c"]
            self.assertEqual(len(unique_ownership), 1)
            self.assertIn("--unsigned-overflow-check", unique_ownership[0])
            span_extensions = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/packed_span_extension.c"]
            self.assertEqual(len(span_extensions), 2)
            for failure, command in enumerate(span_extensions):
                self.assertIn(f"EXTEND_FAILURE={failure}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            unique_text = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/unique_text_ownership.c"]
            self.assertEqual(len(unique_text), 1)
            self.assertIn("--unsigned-overflow-check", unique_text[0])
            argument_text = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_argument_text.c"]
            self.assertEqual(len(argument_text), 1)
            self.assertIn("--unsigned-overflow-check", argument_text[0])
            self.assertGreaterEqual(int(argument_text[0][argument_text[0].index("--unwind") + 1]), 3)
            shared_budget = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/work_budget.c"]
            self.assertEqual(len(shared_budget), 1)
            self.assertIn("--unsigned-overflow-check", shared_budget[0])
            reversals = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_reverse.c"]
            self.assertEqual(len(reversals), 2)
            for encoding, command in zip((8, 16), reversals):
                self.assertIn(f"-D REVERSE_ENCODING={encoding}", command)
                self.assertIn("--unsigned-overflow-check", command)
            edits = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_edit.c"]
            self.assertEqual(len(edits), 2)
            for encoding, command in zip((8, 16), edits):
                self.assertIn(f"EDIT_ENCODING={encoding}", command)
                self.assertIn("--unsigned-overflow-check", command)
            snapshot_lifetime = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/snapshot_lifetime.c"]
            self.assertEqual(len(snapshot_lifetime), 1)
            self.assertIn("--unsigned-overflow-check", snapshot_lifetime[0])
            self.assertGreaterEqual(int(snapshot_lifetime[0][snapshot_lifetime[0].index("--unwind") + 1]), 8)
            native_snapshots = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/packed_span_snapshot.c"]
            self.assertEqual(len(native_snapshots), 4)
            self.assertEqual({cmd[cmd.index("-D")+1] for cmd in native_snapshots},
                             {"SNAPSHOT_WIDTH=1", "SNAPSHOT_WIDTH=2", "SNAPSHOT_WIDTH=4", "SNAPSHOT_WIDTH=8"})
            native_moves = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/packed_span_move.c"]
            self.assertEqual(len(native_moves), 4)
            self.assertEqual({cmd[cmd.index("-D")+1] for cmd in native_moves},
                             {"SNAPSHOT_WIDTH=1", "SNAPSHOT_WIDTH=2", "SNAPSHOT_WIDTH=4", "SNAPSHOT_WIDTH=8"})
            self.assertTrue(all("--unsigned-overflow-check" in cmd for cmd in native_moves))
            self.assertTrue(all("--unsigned-overflow-check" in cmd for cmd in native_snapshots))
            snapshot_graph = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/snapshot_graph.c"]
            self.assertEqual(len(snapshot_graph), 1)
            self.assertIn("--unsigned-overflow-check", snapshot_graph[0])
            self.assertGreaterEqual(int(snapshot_graph[0][snapshot_graph[0].index("--unwind") + 1]), 14)
            source_live = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/snapshot_source_live.c"]
            self.assertEqual(len(source_live), 1)
            self.assertIn("--unsigned-overflow-check",source_live[0])
            self.assertGreaterEqual(int(source_live[0][source_live[0].index("--unwind")+1]),8)
            pointer_ranges = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/pointer_ranges.c"]
            self.assertEqual(len(pointer_ranges), 1)
            self.assertIn("--unsigned-overflow-check", pointer_ranges[0])
            native_table = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_table_layout.c"]
            self.assertEqual(len(native_table), 1)
            self.assertIn("--unsigned-overflow-check", native_table[0])
            table_update = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_table_update.c"]
            self.assertEqual(len(table_update), 1)
            self.assertIn("--unsigned-overflow-check", table_update[0])
            table_loan = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_table_loan.c"]
            self.assertEqual(len(table_loan), 1)
            self.assertIn("--unsigned-overflow-check", table_loan[0])
            result_mode = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_table_result_mode.c"]
            self.assertEqual(len(result_mode), 1)
            self.assertIn("--unsigned-overflow-check", result_mode[0])
            header_transfer = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_text_header_transfer.c"]
            self.assertEqual(len(header_transfer), 1)
            self.assertIn("--unsigned-overflow-check", header_transfer[0])
            for model in ("header_list_index.c", "header_list_set.c", "header_list_take.c"):
                checks = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/" + model]
                self.assertEqual(len(checks), 1)
                self.assertIn("--unsigned-overflow-check", checks[0])
                self.assertGreaterEqual(int(checks[0][checks[0].index("--unwind") + 1]), 10)
            list_loan = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/list_element_loan.c"]
            self.assertEqual(len(list_loan), 1)
            self.assertIn("--unsigned-overflow-check",list_loan[0])
            value_pair = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/value_owner_pair.c"]
            self.assertEqual(len(value_pair), 1)
            self.assertIn("--unsigned-overflow-check", value_pair[0])
            nested = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/nested_list_ownership.c"]
            self.assertEqual(len(nested), 2)
            for take, command in enumerate(nested):
                self.assertIn(f"NESTED_TAKE={take}", command)
                self.assertIn("--unsigned-overflow-check",command)
            nested_update = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/nested_list_update.c"]
            nested_path = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/nested_scalar_path.c"]
            self.assertEqual(len(nested_path), 4)
            for mode, command in enumerate(nested_path):
                self.assertIn(f"NESTED_PATH_PUSH={mode}", command)
                self.assertEqual(command[command.index("--unwind")+1], "10" if mode >= 2 else "5")
                self.assertIn("--unsigned-overflow-check", command)
            self.assertEqual(len(nested_update), 6)
            for mode, command in enumerate(nested_update):
                self.assertIn(f"NESTED_UPDATE_MODE={mode}", command)
                self.assertIn("--unsigned-overflow-check",command)
            header_insert = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/header_list_insert.c"]
            self.assertEqual(len(header_insert), 6)
            for mode, command in enumerate(header_insert):
                self.assertIn(f"HEADER_INSERT_MODE={mode}", command)
                self.assertIn("--unsigned-overflow-check",command)
            header_search = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/header_list_search.c"]
            self.assertEqual(len(header_search), 2)
            for width, command in zip((1, 2), header_search):
                self.assertIn(f"HEADER_SEARCH_WIDTH={width}", command)
                self.assertIn("--unsigned-overflow-check",command)
            header_sort = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/header_list_sort.c"]
            self.assertEqual(len(header_sort), 2)
            for width, command in zip((1, 2), header_sort):
                self.assertIn(f"HEADER_SORT_WIDTH={width}", command)
                self.assertIn("--unsigned-overflow-check",command)
            table_origins = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/table_origin_mask.c"]
            self.assertEqual(len(table_origins), 1)
            self.assertIn("--unsigned-overflow-check", table_origins[0])
            layout_components = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/layout_components.c"]
            self.assertEqual(len(layout_components), 1)
            self.assertIn("--unsigned-overflow-check", layout_components[0])
            self.assertGreaterEqual(int(layout_components[0][layout_components[0].index("--unwind") + 1]), 4)
            short_copy = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_short_copy.c"]
            self.assertEqual(len(short_copy), 1)
            self.assertIn("--unsigned-overflow-check", short_copy[0])
            self.assertGreaterEqual(int(short_copy[0][short_copy[0].index("--unwind") + 1]), 19)
            risc_aliases = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/risc_copy_alias.c"]
            self.assertEqual(len(risc_aliases), 1)
            self.assertIn(f"ALIAS_PCS={6 if large else 5}", risc_aliases[0])
            self.assertIn("--unsigned-overflow-check", risc_aliases[0])
            self.assertGreaterEqual(int(risc_aliases[0][risc_aliases[0].index("--unwind") + 1]), 14 if large else 12)
            static_arguments = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/static_arguments.c"]
            self.assertEqual(len(static_arguments), 1)
            self.assertIn("--unsigned-overflow-check", static_arguments[0])
            self.assertIn("--multi-property", static_arguments[0])
            self.assertGreaterEqual(int(static_arguments[0][static_arguments[0].index("--unwind") + 1]), 4)
            static_graph = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/static_argument_graph.c"]
            self.assertEqual(len(static_graph), 1)
            self.assertIn("--unsigned-overflow-check", static_graph[0])
            self.assertIn("--multi-property", static_graph[0])
            self.assertGreaterEqual(int(static_graph[0][static_graph[0].index("--unwind") + 1]), 5)
            reason_names = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/reason_names.c"]
            self.assertEqual(len(reason_names),1)
            self.assertIn("--unsigned-overflow-check",reason_names[0])
            self.assertIn("--multi-property",reason_names[0])
            self.assertGreaterEqual(int(reason_names[0][reason_names[0].index("--unwind")+1]),26)
            duties = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/duty_chain.c"]
            self.assertEqual(len(duties), 4)
            for removal, command in enumerate(duties):
                self.assertIn(f"DUTY_REMOVE={removal}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertGreaterEqual(int(command[command.index("--unwind") + 1]), 8)
            nodes = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/node_chain.c"]
            self.assertEqual(len(nodes), 3)
            for removal, command in enumerate(nodes):
                self.assertIn(f"NODE_REMOVE={removal}", command)
                self.assertIn("--unsigned-overflow-check", command)
            cleanup = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/cleanup_order.c"]
            self.assertEqual(len(cleanup), 1)
            self.assertIn("--unsigned-overflow-check", cleanup[0])
            self.assertIn("--multi-property", cleanup[0])
            native_cleanup = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_cleanup_frame.c"]
            self.assertEqual(len(native_cleanup), 1)
            self.assertIn("--unsigned-overflow-check", native_cleanup[0])
            self.assertIn("--multi-property", native_cleanup[0])
            native_outcome = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_outcome_ownership.c"]
            self.assertEqual(len(native_outcome), 1)
            self.assertIn("--unsigned-overflow-check", native_outcome[0])
            self.assertIn("--multi-property", native_outcome[0])
            list_outcome = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_outcome_list_ownership.c"]
            self.assertEqual(len(list_outcome), 1)
            self.assertIn("--unsigned-overflow-check", list_outcome[0])
            self.assertIn("--multi-property", list_outcome[0])
            nested_outcomes = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_outcome_nested_ownership.c"]
            self.assertEqual(len(nested_outcomes), 2)
            for take, command in enumerate(nested_outcomes):
                self.assertIn(f"NESTED_OUTCOME_TAKE={take}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            header_outcomes = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_outcome_header_ownership.c"]
            self.assertEqual(len(header_outcomes), 3)
            for mode, command in enumerate(header_outcomes):
                self.assertIn(f"HEADER_OUTCOME_MODE={mode}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            header_clones = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/header_list_clone.c"]
            self.assertEqual(len(header_clones), 8)
            for j, command in enumerate(header_clones):
                self.assertIn(f"HEADER_CLONE_WIDTH={j//4+1}", command)
                self.assertIn(f"HEADER_CLONE_FAILURE={j%4}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            nested_clones = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/nested_list_clone.c"]
            self.assertEqual(len(nested_clones), 4)
            for mode, command in enumerate(nested_clones):
                self.assertIn(f"CLONE_FAILURE={mode}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            nested_borrows = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/nested_list_borrow.c"]
            self.assertEqual(len(nested_borrows), 2)
            for span, command in enumerate(nested_borrows):
                self.assertIn(f"NESTED_BORROW_SPAN={span}", command)
                self.assertIn("--unsigned-overflow-check", command)
            nested_snapshots = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/nested_list_snapshot.c"]
            self.assertEqual(len(nested_snapshots), 10 if large else 7)
            for failure, command in enumerate(nested_snapshots[:5]):
                self.assertIn(f"SNAPSHOT_FAIL={failure}", command)
                self.assertIn(f"SNAPSHOT_FINAL_DROP={int(large)}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            for failure, command in zip(range(5) if large else (2,4), nested_snapshots[5:]):
                self.assertIn(f"SNAPSHOT_FAIL={failure}", command)
                self.assertIn("SNAPSHOT_SPAN=1", command)
            risc_outcomes = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/risc_outcome_layout.c"]
            self.assertEqual(len(risc_outcomes), 1)
            self.assertIn("--unsigned-overflow-check", risc_outcomes[0])
            self.assertIn("--multi-property", risc_outcomes[0])
            risc_headers = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/risc_outcome_header_origin.c"]
            self.assertEqual(len(risc_headers), 1)
            self.assertIn("--unsigned-overflow-check", risc_headers[0])
            self.assertIn("--multi-property", risc_headers[0])
            text_modes = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/outcome_text_origin.c"]
            self.assertEqual(len(text_modes), 4)
            for mode, command in enumerate(text_modes):
                self.assertIn(f"OUTCOME_MODE={mode}", command)
                self.assertIn("--unsigned-overflow-check", command)
                self.assertIn("--multi-property", command)
            loan_forward = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/text_loan_forward.c"]
            self.assertEqual(len(loan_forward), 1)
            self.assertIn(f"LOAN_DAG={7 if large else 5}", loan_forward[0])
            self.assertIn("--multi-property", loan_forward[0])
            list_format = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_list_format.c"]
            self.assertEqual(len(list_format), 2)
            self.assertEqual({cmd[cmd.index("-D")+1] for cmd in list_format},
                             {"FORMAT_BOOL=0", "FORMAT_BOOL=1"})
            self.assertTrue(all("--unsigned-overflow-check" in cmd for cmd in list_format))
            take = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_list_take.c"]
            self.assertEqual(len(take), 1)
            self.assertIn("--unsigned-overflow-check", take[0])
            self.assertIn("--multi-property", take[0])
            fixed_owners = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_fixed_owner.c"]
            self.assertEqual(len(fixed_owners), 2)
            for mode, cmd in enumerate(fixed_owners):
                self.assertIn(f"FIXED_ZERO={mode}", cmd)
                self.assertIn("--unsigned-overflow-check", cmd)
                self.assertIn("--multi-property", cmd)
            rebound = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/borrowed_parameter_rebind.c"]
            self.assertEqual(len(rebound), 1)
            self.assertIn("--unsigned-overflow-check", rebound[0])
            self.assertIn("--multi-property", rebound[0])
            rest_borrow = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/rest_borrow_lifetime.c"]
            self.assertEqual(len(rest_borrow), 1)
            self.assertIn("--unsigned-overflow-check", rest_borrow[0])
            self.assertIn("--multi-property", rest_borrow[0])
            row_cursor = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/contiguous_row_cursor.c"]
            self.assertEqual(len(row_cursor), 1)
            self.assertIn("--unsigned-overflow-check", row_cursor[0])
            self.assertIn("--multi-property", row_cursor[0])
            native_header_rows = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_header_rows.c"]
            self.assertEqual(len(native_header_rows), 3)
            for block, cmd in zip((0,1,4),native_header_rows):
                self.assertIn(f"HEADER_ROW_BLOCK={block}",cmd)
                self.assertIn("--unsigned-overflow-check",cmd)
                self.assertEqual(cmd[cmd.index("--unwind")+1],"4")
            row_header_moves = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_header_row_ownership.c"]
            self.assertEqual(len(row_header_moves), 2)
            for move,cmd in enumerate(row_header_moves):
                self.assertIn(f"ROW_OWNERSHIP_MOVE={move}",cmd)
                self.assertIn("--multi-property",cmd)
                self.assertIn("__memcpy_impl:0:10",cmd)
            row_snapshots = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/native_header_row_snapshot.c"]
            self.assertEqual(len(row_snapshots),1)
            self.assertIn("ROW_SNAPSHOT_FAILURE=0",row_snapshots[0])
            self.assertIn("--unsigned-overflow-check",row_snapshots[0])
            header_patterns = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/header_list_pattern.c"]
            self.assertEqual(len(header_patterns), 2)
            self.assertIn("HEADER_PATTERN_MOVE=0",header_patterns[0])
            self.assertIn("HEADER_PATTERN_MOVE=1",header_patterns[1])
            self.assertTrue(all("--multi-property" in cmd for cmd in header_patterns))
            header_snapshots = [cmd for cmd in all_commands if cmd[-1] == "tests/verification/header_list_snapshot.c"]
            self.assertEqual(len(header_snapshots),4)
            for mode,cmd in enumerate(header_snapshots):
                self.assertIn(f"HEADER_SNAPSHOT_FAILURE={mode}",cmd)
                self.assertIn("--unsigned-overflow-check",cmd)
                self.assertEqual(cmd[cmd.index("--unwind")+1],"4")
            for name in ("native_print_owner", "native_deferred_alias", "native_deferred_text", "native_linear_list_transfer", "native_piece_call"):
                owner_checks = [cmd for cmd in all_commands if cmd[-1] == f"tests/verification/{name}.c"]
                self.assertEqual(len(owner_checks), 1)
                self.assertIn("--multi-property", owner_checks[0])
                self.assertIn("--unsigned-overflow-check", owner_checks[0])
                self.assertEqual(owner_checks[0][owner_checks[0].index("--unwind")+1], "6")
            relocation, risc, heap, rows, frames, origins, dependencies, join, result, packets, cells, borrowed_windows, borrowed_text_windows, text_loans, owner_flow, formats, *views, search, wide_search, scalar_search, comparison, mutation, divide, relation, encoding, spread, outputs, effects, points, rounding, units, borrow_pointer, copy_snapshot, task_layout, thread_span, parallel_packet, lazy_array, task_reason, validation, trim8, trim16, replace, repeat, ownership, lifetime = [cmd for cmd in all_commands if cmd[-1] not in ("tests/verification/native_print_owner.c", "tests/verification/native_deferred_alias.c", "tests/verification/native_deferred_text.c", "tests/verification/native_linear_list_transfer.c", "tests/verification/native_piece_call.c", "tests/verification/rest_borrow_lifetime.c", "tests/verification/native_list_take.c", "tests/verification/native_fixed_owner.c", "tests/verification/borrowed_parameter_rebind.c", "tests/verification/contiguous_row_cursor.c", "tests/verification/native_header_rows.c", "tests/verification/native_header_row_ownership.c", "tests/verification/native_header_row_snapshot.c", "tests/verification/text_loan_forward.c", "tests/verification/native_list_format.c", "tests/verification/header_list_clone.c", "tests/verification/header_list_pattern.c", "tests/verification/header_list_snapshot.c", "tests/verification/native_outcome_header_ownership.c", "tests/verification/nested_list_clone.c", "tests/verification/nested_list_snapshot.c", "tests/verification/nested_list_borrow.c", "tests/verification/native_outcome_nested_ownership.c", "tests/verification/risc_outcome_header_origin.c", "tests/verification/risc_outcome_layout.c", "tests/verification/native_outcome_list_ownership.c", "tests/verification/native_cleanup_frame.c", "tests/verification/outcome_text_origin.c", "tests/verification/native_outcome_ownership.c", "tests/verification/cleanup_order.c", "tests/verification/node_chain.c", "tests/verification/duty_chain.c", "tests/verification/layout_components.c", "tests/verification/text_short_copy.c", "tests/verification/direct_array.c", "tests/verification/text_reverse.c", "tests/verification/text_view_types.c", "tests/verification/text_edit.c", "tests/verification/text_view_list_layout.c", "tests/verification/text_view_list_ownership.c", "tests/verification/unique_packed_ownership.c", "tests/verification/packed_span_extension.c", "tests/verification/unique_text_ownership.c", "tests/verification/native_argument_text.c", "tests/verification/work_budget.c", "tests/verification/header_list_ownership.c", "tests/verification/list_element_loan.c", "tests/verification/value_owner_pair.c", "tests/verification/nested_list_ownership.c", "tests/verification/nested_list_update.c", "tests/verification/nested_scalar_path.c", "tests/verification/header_list_index.c", "tests/verification/header_list_set.c", "tests/verification/header_list_take.c", "tests/verification/header_list_insert.c", "tests/verification/header_list_search.c", "tests/verification/header_list_sort.c", "tests/verification/outcome_layout.c", "tests/verification/snapshot_lifetime.c", "tests/verification/packed_span_snapshot.c", "tests/verification/packed_span_move.c", "tests/verification/snapshot_graph.c", "tests/verification/snapshot_source_live.c", "tests/verification/pointer_ranges.c", "tests/verification/native_table_layout.c", "tests/verification/native_table_update.c", "tests/verification/native_table_loan.c", "tests/verification/native_table_result_mode.c", "tests/verification/native_text_header_transfer.c", "tests/verification/table_origin_mask.c", "tests/verification/risc_copy_alias.c", "tests/verification/static_arguments.c", "tests/verification/static_argument_graph.c", "tests/verification/reason_names.c")]
            size = int(relocation[relocation.index("-D") + 1].split("=")[1])
            self.assertEqual(size, 32 if large else 8)
            self.assertGreater(int(relocation[relocation.index("--unwind") + 1]), size)
            self.assertEqual(risc[-1], "tests/verification/risc.c")
            self.assertEqual(rows[-1], "tests/verification/rows.c")
            self.assertEqual(frames[-1], "tests/verification/frames.c")
            self.assertEqual(origins[-1], "tests/verification/text_origins.c")
            self.assertIn(f"ORIGIN_SLOTS={4 if large else 3}", origins)
            self.assertEqual(dependencies[-1], "tests/verification/argument_layout.c")
            self.assertIn(f"ARGUMENT_NODES={4 if large else 3}", dependencies)
            self.assertEqual(join[-1], "tests/verification/text_join.c")
            self.assertIn(f"JOIN_PARTS={4 if large else 3}", join)
            self.assertEqual(result[-1], "tests/verification/text_result.c")
            self.assertEqual(packets[-1], "tests/verification/argument_packets.c")
            self.assertIn(f"PACKET_SLOTS={16 if large else 8}", packets)
            self.assertEqual(cells[-1], "tests/verification/scalar_cells.c")
            self.assertEqual(borrowed_windows[-1], "tests/verification/borrowed_windows.c")
            self.assertIn(f"WINDOW_LIMIT={16 if large else 8}", borrowed_windows)
            self.assertEqual(borrowed_text_windows[-1], "tests/verification/borrowed_text_windows.c")
            self.assertIn(f"TEXT_WINDOW_LIMIT={16 if large else 8}", borrowed_text_windows)
            slices = views
            self.assertEqual(len(slices), 5)
            self.assertEqual(formats[-1], "tests/verification/formats.c")
            self.assertIn(f"FORMAT_PART_LIMIT={16 if large else 8}", formats)
            self.assertEqual(text_loans[-1], "tests/verification/text_loans.c")
            self.assertIn(f"LOAN_OPS={7 if large else 5}", text_loans)
            self.assertEqual(owner_flow[-1], "tests/verification/text_owner_flow.c")
            self.assertIn(f"LOAN_OPS={7 if large else 5}", owner_flow)
            self.assertEqual(repeat[-1], "tests/verification/text_repeat.c")
            self.assertIn("--unsigned-overflow-check", repeat)
            self.assertEqual(ownership[-1], "tests/verification/text_ownership.c")
            self.assertIn(f"OWNERSHIP_NODES={3 if large else 2}", ownership)
            self.assertEqual(lifetime[-1], "tests/verification/fixed_lifetime.c")
            self.assertIn(f"LIFETIME_TARGETS={8 if large else 4}", lifetime)
            self.assertEqual(search[-1], "tests/verification/search.c")
            self.assertIn(f"SEARCH_BYTES={8 if large else 4}", search)
            self.assertEqual(int(search[search.index("--unwind") + 1]), 10 if large else 6)
            self.assertEqual(wide_search[-1], "tests/verification/search.c")
            self.assertIn("SEARCH_WIDTH=2", wide_search)
            self.assertEqual(scalar_search[-1], "tests/verification/scalar_search.c")
            self.assertIn(f"SEARCH_CELLS={8 if large else 4}", scalar_search)
            self.assertEqual(comparison[-1], "tests/verification/scalar_compare.c")
            self.assertIn(f"COMPARE_CELLS={8 if large else 4}", comparison)
            self.assertEqual(mutation[-1], "tests/verification/scalar_mutation.c")
            self.assertEqual(relation[-1], "tests/verification/type_relation.c")
            self.assertEqual(encoding[-1], "tests/verification/unicode_encoding.c")
            self.assertIn("--unsigned-overflow-check", encoding)
            self.assertEqual(spread[-1], "tests/verification/principal_spread.c")
            self.assertEqual(outputs[-1], "tests/verification/principal_outputs.c")
            self.assertEqual(effects[-1], "tests/verification/principal_effects.c")
            self.assertIn("--unsigned-overflow-check", effects)
            self.assertEqual(points[-1], "tests/verification/unit_point.c")
            self.assertEqual(rounding[-1], "tests/verification/unit_rounding.c")
            self.assertIn("--unsigned-overflow-check", rounding)
            self.assertEqual(units[-1], "tests/verification/unit_parse.c")
            self.assertIn(f"UNIT_CELLS={8 if large else 4}", units)
            self.assertEqual(borrow_pointer[-1], "tests/verification/borrow_pointer.c")
            self.assertIn("--unsigned-overflow-check", borrow_pointer)
            self.assertEqual(copy_snapshot[-1], "tests/verification/copy_snapshot.c")
            self.assertIn("--unsigned-overflow-check", copy_snapshot)
            self.assertEqual(task_layout[-1], "tests/verification/task_layout.c")
            self.assertIn("--unsigned-overflow-check", task_layout)
            self.assertEqual(thread_span[-1], "tests/verification/thread_span_layout.c")
            self.assertIn("--unsigned-overflow-check", thread_span)
            self.assertIn("--multi-property", thread_span)
            self.assertEqual(parallel_packet[-1], "tests/verification/parallel_packet_layout.c")
            self.assertIn("--unsigned-overflow-check", parallel_packet)
            self.assertIn("--multi-property", parallel_packet)
            self.assertEqual(lazy_array[-1], "tests/verification/lazy_array_layout.c")
            self.assertIn("--unsigned-overflow-check", lazy_array)
            self.assertIn("--multi-property", lazy_array)
            self.assertEqual(task_reason[-1], "tests/verification/task_reason.c")
            self.assertIn("--unsigned-overflow-check", task_reason)
            self.assertIn("--multi-property", task_reason)
            self.assertIn("--unsigned-overflow-check", spread)
            self.assertEqual(validation[-1], "tests/verification/utf8_validation.c")
            self.assertIn("--unsigned-overflow-check", validation)
            for bits, trim in ((8, trim8), (16, trim16)):
                self.assertEqual(trim[-1], "tests/verification/native_trim.c")
                self.assertIn(f"TRIM_ENCODING={bits}", trim)
                self.assertIn("--unsigned-overflow-check", trim)
            self.assertEqual(replace[-1], "tests/verification/text_replace.c")
            self.assertIn("--unsigned-overflow-check", replace)
            for width, cmd in zip((0, 1, 2, 4, 8), slices):
                self.assertEqual(cmd[-1], "tests/verification/slices.c")
                self.assertIn(f"SLICE_WIDTH={width}", cmd)
            for cmd in (relocation, risc, heap, rows, frames, origins, dependencies, join, result, packets, cells, borrowed_windows, borrowed_text_windows, text_loans, owner_flow, formats, *views, search, scalar_search, comparison, mutation):
                self.assertIn("--unsigned-overflow-check", cmd)
            for cmd in (relocation, risc, heap, rows, frames, origins, dependencies, join, result, packets, cells, borrowed_windows, borrowed_text_windows, text_loans, owner_flow, formats, *views, search, scalar_search, comparison, mutation, divide):
                self.assertIn("--overflow-check", cmd)
                self.assertNotIn("--no-unwinding-assertions", cmd)

    def test_proof_cache_tracks_transitive_headers_and_rejects_dynamic_includes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "src").mkdir()
            (root / "src/a.h").write_text('#include "b.h"\n')
            (root / "src/b.h").write_text('enum { X=1 };\n')
            (root / "src/unrelated.h").write_text('enum { U=1 };\n')
            (root / "check.c").write_text('#include "a.h"\n#include <assert.h>\n')
            command = ["esbmc", "-Isrc", "--64", "check.c"]
            initial = local_sources(root, command)
            self.assertEqual(set(initial), {"check.c", "src/a.h", "src/b.h"})
            (root / "src/unrelated.h").write_text('enum { U=2 };\n')
            self.assertEqual(initial, local_sources(root, command))
            (root / "src/b.h").write_text('enum { X=2 };\n')
            self.assertNotEqual(initial, local_sources(root, command))
            (root / "src/a.h").write_text('#define HEADER "b.h"\n#include HEADER\n')
            self.assertIsNone(local_sources(root, command))
            (root / "src/a.h").write_text('#include <external.h>\n')
            self.assertIsNone(local_sources(root, command))

    def test_proof_cache_requires_exact_model_tool_and_valid_report(self):
        ok = "** 0 of 1 properties failed, 1 passed\nVERIFICATION SUCCESSFUL\n"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tests/verification").mkdir(parents=True)
            (root / "tests/verification/run.py").write_text("runner-v1")
            (root / "check.c").write_text("int main(void) { return 0; }")
            tool = root / "esbmc"
            elf = bytearray(120)
            elf[:6] = b"\x7fELF\x02\x01"
            struct.pack_into("<Q", elf, 32, 64)
            struct.pack_into("<HH", elf, 54, 56, 1)
            struct.pack_into("<I", elf, 64, 1)
            tool.write_bytes(elf)
            with patch("verification.proof_cache.shutil.which", return_value=str(tool)):
                cache = ProofCache(root, root / "cache", "invoke-v1")
            command = ["esbmc", "--64", "check.c"]
            def model(timing, statement="RETURN: 0"):
                return SimpleNamespace(returncode=0, stdout=f"Target with esbmclibc\nGOTO program creation time: {timing}s\n{statement}\nEND_FUNCTION\n")
            with patch("verification.proof_cache.subprocess.run", side_effect=[model(1), model(2), model(3, "RETURN: 1")]):
                key = cache.key(command)
                self.assertIsNotNone(key)
                self.assertEqual(key, cache.key(command))
                self.assertNotEqual(key, cache.key(command))
            (root / "tests/verification/run.py").write_text("new-unrelated-inventory")
            with patch("verification.proof_cache.shutil.which", return_value=str(tool)):
                same = ProofCache(root, root / "cache", "invoke-v1")
                changed = ProofCache(root, root / "cache", "invoke-v2")
            with patch("verification.proof_cache.subprocess.run", return_value=model(5)):
                self.assertEqual(same.key(command), key)
                self.assertNotEqual(changed.key(command), key)
            cache.write(key, ok)
            self.assertEqual(cache.read(key), ok)
            with patch.object(cache, "key", return_value=key), patch("verification.run.subprocess.run") as runner:
                self.assertTrue(run_command(("esbmc", command, False), cache)[0])
                runner.assert_not_called()
            cache.write(key, "VERIFICATION FAILED")
            with patch.object(cache, "key", return_value=key), patch("verification.run.subprocess.run",
                        return_value=SimpleNamespace(returncode=1, stdout="VERIFICATION FAILED")) as runner:
                self.assertFalse(run_command(("esbmc", command, False), cache)[0])
                runner.assert_called_once()
            self.assertEqual(cache.read(key), "VERIFICATION FAILED")
            tool.write_bytes(bytes(elf) + b"modified")
            self.assertIsNone(cache.key(command))

    def test_wp_relocation_scope_matches_byte_pointer_direct_calls(self):
        command, = commands("wp", False)
        self.assertIn("-wp-rte", command)
        self.assertIn("-rte-no-pointer-call", command)
        self.assertIn("-no-warn-unaligned-pointer", command)
        self.assertEqual(command[command.index("-wp-fct") + 1],
                         "write_encoded32,put_displacement32,put_relative32")
        self.assertEqual(command[-1], "tests/verification/relocation.c")

    def test_wp_blocks_explicitly_if_local_solver_socket_is_unavailable(self):
        work = ("wp", ["frama-c", "-wp", "relocation.c"], False)
        with patch("verification.run.socket.socket", side_effect=PermissionError("blocked")), \
             patch("verification.run.run_command") as runner:
            ok, log = run_checked_command(work)
            self.assertFalse(ok)
            self.assertIn("Why3 local socket unavailable", "\n".join(log))
            runner.assert_not_called()
            self.assertFalse(verified("wp", "\n".join(log)))

    def test_runner_checks_status_and_report(self):
        for tool, status, text in [("lean", 1, ""), ("lean", 0, "warning: sorry"),
                                    ("wp", 0, "[wp] Proved goals: 4 / 5"), ("eva", 0, ""), ("esbmc", 0, "")]:
            with self.subTest(tool=tool), patch("sys.argv", ["run", "--tool", tool]), \
                 patch("subprocess.run", return_value=SimpleNamespace(returncode=status, stdout=text)), \
                 patch("builtins.print"):
                self.assertEqual(main(), 1)

    def test_parallel_runner_checks_each_independent_harness(self):
        expected = [tuple(cmd) for cmd in commands("esbmc", False)]
        calls = []

        def run(cmd, **kwargs):
            calls.append(tuple(cmd))
            if cmd[-1].endswith("heap.c"):
                return SimpleNamespace(returncode=1, stdout="VERIFICATION FAILED")
            return SimpleNamespace(returncode=0, stdout="** 0 of 1 properties failed, 1 passed\nVERIFICATION SUCCESSFUL\n")

        with patch("sys.argv", ["run", "--tool", "esbmc", "--jobs", "4"]), \
             patch("subprocess.run", side_effect=run), patch("builtins.print"):
            self.assertEqual(main(), 1)
        self.assertCountEqual(calls, expected)
