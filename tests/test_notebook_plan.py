import json
import random

from test_notebook import NotebookCase, SAMPLE, cell


FLOW = cell("init", "xs = [1, 2]\nn = 1") + cell("first", "n += 2") + \
       cell("append", "xs.append(n)") + cell("unrelated", "print(100)") + cell("display", "print(xs, n)")


class NotebookRuns(NotebookCase):
    def plan(self, name=None, *flags):
        selector = ["--cell", name] if name else []
        return json.loads(self.notebook("run", *selector, "--plan", "--json", *flags).stdout)

    def selected(self, name, *flags, status=0, stdin=b""):
        return self.command("notebook", "run", self.path, "--cell", name, *flags, status=status, stdin=stdin)

    def test_opening_a_notebook_never_runs_it(self):
        self.source(cell("danger", 'print("never"); panic("never")'))
        preview = self.command("notebook", self.path)
        self.assertIn(b"Notebook plan", preview.stdout)
        self.assertIn(b"danger", preview.stdout)
        self.assertNotIn(b"never", preview.stdout + preview.stderr)
        data = json.loads(self.command("notebook", self.path, "--json").stdout)
        self.assertEqual(data, self.plan())
        self.assertEqual(data["required"], ["io.write"])
        self.assertEqual(list(self.work.iterdir()), [self.path])

    def test_transitive_writes_and_skipped_independent_effect(self):
        self.source(FLOW)
        data = self.plan("display")
        self.assertEqual([c["name"] for c in data["cells"] if c["run"]], ["init", "first", "append", "display"])
        self.assertEqual(data["cells"][2]["depends"], ["init", "first"])
        self.assertEqual(data["cells"][0]["writes"], 2)
        self.assertIn("append", data["cells"][4]["depends"])
        self.assertEqual(self.selected("display", "--allow", "io.write").stdout, b"[1, 2, 3] 3\n")
        self.assertEqual(self.selected("first").stdout, b"")
        self.assertEqual(self.notebook("run", "--fresh").stdout, b"100\n[1, 2, 3] 3\n")

    def test_selected_cell_rechecks_entire_source(self):
        self.source(FLOW + cell("broken", "print(missing)"))
        for flags in [(), ("--plan",), ("--allow=io.write",)]:
            with self.subTest(flags=flags):
                result = self.selected("display", *flags, status=1)
                self.assertIn(b"cell broken", result.stderr)
                self.assertEqual(result.stdout, b"")

    def test_capabilities_are_validated_before_execution(self):
        self.source(cell("producer", 'print("begin")\nvalue = read_line(stdin)') +
                    cell("show", "print(value)"))
        self.assertEqual(self.plan("show")["required"], ["io.read", "io.write"])
        for grant in [(), ("--allow=io.write",), ("--allow", "io.read")]:
            with self.subTest(grant=grant):
                result = self.selected("show", *grant, status=1)
                self.assertEqual(result.stdout, b"")
                self.assertIn(b"requires --allow", result.stderr)
        for value in [b"first\n", b"second\n"]:
            result = self.selected("show", "--allow=io.read,io.write", stdin=value)
            self.assertEqual(result.stdout, b"begin\n" + value)
        result = self.notebook("run", "--fresh", "--allow", "io.write", status=1)
        self.assertIn(b"requires --allow", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_read_order_is_preserved(self):
        self.source(cell("first", "first = read_line(stdin)") + cell("second", "second = read_line(stdin)") +
                    cell("show", "print(second)"))
        plan = self.plan("show")
        self.assertIn("first", plan["cells"][1]["depends"])
        result = self.selected("show", "--allow", "io.write", "--allow", "io.read", stdin=b"a\nb\n")
        self.assertEqual(result.stdout, b"b\n")

    def test_failed_producer_does_not_publish_state(self):
        self.source(cell("produce", 'print("start")\nvalue = read_line(stdin)\nassert value != "bad"') +
                    cell("show", "print(value)"))
        failed = self.selected("show", "--allow", "io.read,io.write", stdin=b"bad\n", status=1)
        self.assertEqual(failed.stdout, b"start\n")
        self.assertIn(b"panic", failed.stderr)
        self.assertEqual(self.selected("show", "--allow", "io.read,io.write", stdin=b"ok\n").stdout, b"start\nok\n")

    def test_same_file_plan_has_stable_identity_independent_of_workers(self):
        before = self.plan("display", "-j1")
        identity = before["identity"]
        self.assertEqual(before, self.plan("display", "-j4"))
        self.assertEqual(len(identity), 64)
        result = self.selected("display", "--allow=io.write", "--expect", identity)
        self.assertEqual(result.stdout, b"42\n")
        for name, flags in [("display", ["--target=v1"]), ("values", []), ("display", ["--proof-budget", "5"])]:
            failed = self.selected(name, "--allow=io.write", "--expect", identity, *flags, status=1)
            self.assertIn(b"stale notebook plan", failed.stderr)
        self.source(SAMPLE.replace("21", "22"))
        self.assertIn(b"stale", self.selected("display", "--expect=" + identity, status=1).stderr)
        self.assertEqual(self.selected("display", "--allow=io.write").stdout, b"44\n")

    def test_import_change_invalidates_reviewed_plan(self):
        dependency = self.work / "math.q"
        dependency.write_text("answer() { return 42 }\n")
        self.source(cell("setup", '#import "math.q" as helper') + cell("report", "print(helper.answer())"))
        before = self.plan("report")
        dependency.write_text("answer() { return 44 }\n")
        self.assertNotEqual(self.plan("report")["identity"], before["identity"])
        failed = self.selected("report", "--allow", "io.write", "--expect", before["identity"], status=1)
        self.assertEqual(failed.stdout, b"")
        self.assertIn(b"stale", failed.stderr)

    def test_tests_and_explicit_main_are_selected_independently(self):
        self.assertEqual(self.selected("setup", "--allow", "io.write").stdout, b"tested\nPASS works\n")
        self.assertEqual(self.selected("display", "--allow", "io.write").stdout, b"42\n")
        self.source(cell("main_entry", 'main() { print("hello") }') + cell("test_entry", 'test "pass" { assert true }'))
        self.assertEqual(self.selected("test_entry").stdout, b"PASS pass\n")
        self.assertEqual(self.selected("main_entry", "--allow=io.write").stdout, b"hello\n")

    def test_struct_field_mutation_and_conditional_versions(self):
        self.source(cell("shape", "struct Item { int n }") + cell("init", "v = Item(3)\nanswer = 0") +
                    cell("field", "v.n += 5") + cell("update", "if v.n > 4 { answer = v.n }") +
                    cell("display", "print(answer)"))
        selected = self.plan("display")
        self.assertEqual([c["name"] for c in selected["cells"] if c["run"]], ["init", "field", "update", "display"])
        self.assertEqual(self.selected("display", "--allow=io.write").stdout, b"8\n")

    def test_unknown_and_malformed_options(self):
        for args in [("--cell", "missing"), ("--cell", "setup", "--cell", "values"), ("--allow", "all"),
                     ("--allow=io.read,",), ("--json",), ("--cell=bad name",), ("--expect",), ("--cell",)]:
            with self.subTest(args=args):
                result = self.notebook("run", *args, status=1)
                self.assertEqual(result.stdout, b"")

    def test_source_symlinks_cannot_change_notebook_authority(self):
        plain = self.work / "plain.q"
        plain.write_text("print(99)\n")
        disguise = self.work / "disguise.q.md"
        disguise.symlink_to(plain)
        self.assertEqual(self.command("run", plain).stdout, b"99\n")
        self.command("run", disguise, status=1)
        result = self.command("notebook", "run", disguise, "--fresh", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"cannot change notebook format", result.stderr)

    def test_many_cells_and_changed_prefix_match_clean_execution(self):
        rng = random.Random(5790)
        source = [cell("init", "n = 1")]
        total = 1
        for i in range(140):
            if i % 7:
                value = rng.randint(1, 5)
                source.append(cell(f"update_{i}", f"n += {value}"))
                total += value
            else:
                source.append(cell(f"other_{i}", 'print("skip")'))
        source.append(cell("display", "print(n)"))
        self.source("".join(source))
        self.assertEqual(self.selected("display", "--allow", "io.write").stdout, f"{total}\n".encode())
        self.assertEqual(self.notebook("run", "--fresh").stdout.splitlines()[-1], str(total).encode())
        plan = self.plan("display")
        self.assertTrue(all(not item["run"] for item in plan["cells"] if item["name"].startswith("other_")))
