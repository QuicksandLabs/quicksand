import concurrent.futures
import hashlib
import os
import shutil
import subprocess
import unittest

from support import CompilerCase, QS


BASE = """increment(int n) {
    return n + 1
}
main() {
    print(increment(4))
}
"""
RISK = BASE.replace("increment(4)", "increment(2147483647)")


class BuildDiffTests(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(BASE)

    def review(self, *args):
        return self.command("build", "--diff", *args).stdout.decode()

    def state(self):
        return {
            p.relative_to(self.work): (p.stat().st_mtime_ns, hashlib.sha256(p.read_bytes()).digest())
            for p in self.work.rglob("*") if p.is_file()
        }

    def test_first_review_is_read_only(self):
        before = self.state()
        result = self.review()
        self.assertIn("no earlier authenticated build", result)
        self.assertIn("instance main.q::increment(int)", result)
        self.assertIn("check IntegerOverflow #1  proved", result)
        self.assertIn("effects  io.write", result)
        self.assertIn("Linux amd64 x86-64-v3", result)
        self.assertNotIn("\x1b", result)
        self.assertEqual(self.state(), before)
        self.assertEqual(list(self.work.iterdir()), [self.path])

    def test_inferred_text_mutability_is_part_of_the_signature(self):
        source = 'edit(s) { s[0] = 65; return s }\nword = "cat"\nprint(edit(word))\n'
        self.source(source)
        self.assertIn("edit(mutable(str))", self.review())
        self.command("build")
        self.source(source.replace("s[0] = 65", 's += "!"'))
        result = self.review()
        self.assertIn("edit(growable(str))", result)
        self.assertIn("edit(mutable(str))", result)

    def test_check_and_run_do_not_publish_a_build(self):
        self.command("check")
        self.command("run")
        self.assertIn("no earlier authenticated build", self.review())
        self.command("build")
        self.assertIn("No changes", self.review())

    def test_absolute_source_outside_the_current_directory(self):
        self.command("build")
        self.source(RISK)
        sibling = self.work / "empty"
        sibling.mkdir()
        env = dict(os.environ, XDG_CACHE_HOME=str(self.work / "cache"), XDG_STATE_HOME=str(self.work / "state"))
        result = subprocess.run([QS, "build", "--diff", str(self.path)], cwd=sibling, env=env,
                                capture_output=True, timeout=5, check=True)
        self.assertIn(b"proved -> retained", result.stdout)
        self.assertEqual(list(sibling.iterdir()), [])

    def test_proofs_and_transitive_effects_follow_the_call_graph(self):
        self.command("build")
        self.source(RISK)
        before = self.state()
        changes = self.review()
        self.assertIn("check IntegerOverflow #1  proved -> retained", changes)
        self.assertIn("outcomes  ok -> IntegerOverflow", changes)
        self.assertIn("effects  io.write -> panic, io.write", changes)
        self.assertIn("at main.q:2:", changes)
        self.assertNotIn("image  file size", changes)
        self.assertEqual(changes, self.review("-j1"))
        self.assertEqual(changes, self.review("-j4"))
        self.assertEqual(before, self.state())
        self.command("build")
        self.assertIn("No changes", self.review())

    def test_proof_budget_is_an_input_to_the_review(self):
        self.command("build")
        changes = self.review("--proof-budget", "0")
        self.assertIn("proof budget  10000 -> 0", changes)
        self.assertIn("check IntegerOverflow #1  proved -> retained", changes)
        self.assertIn("No changes", self.review())

    def test_image_comparison_uses_emitted_measurements(self):
        self.source("bits(int x) { return popcount(x) }\nmain() { print(bits(7)) }\n")
        self.command("build", "--target=v3")
        old = (self.work / "main").read_bytes()
        self.command("build", "--target=v1", "--cpu", "zen5")
        new = (self.work / "main").read_bytes()
        self.assertNotEqual(old, new)
        changes = self.review("previous..last")
        self.assertIn("CPU model  generic -> zen5", changes)
        self.assertIn("x86-64-v3 -> Linux amd64 x86-64-v1", changes)
        self.assertIn("CPU guard  POPCNT -> none", changes)
        self.assertIn("lowering #1  popcnt -> scalar bit count", changes)
        self.assertIn(hashlib.sha256(old).hexdigest(), changes)
        self.assertIn(hashlib.sha256(new).hexdigest(), changes)
        self.assertIn(f"file size  {len(old)} bytes -> {len(new)} bytes", changes)
        self.assertEqual(changes, self.command("build", "--diff=previous..last").stdout.decode())
        self.command("build", "--target=v1", "--cpu", "zen5")
        self.assertEqual(changes, self.review("previous..last"))

    def test_cache_hits_republish_the_correct_profile(self):
        self.command("build", "--target=v1")
        self.command("build", "--target=v2")
        result = self.command("build", "--target=v1", "--timings")
        self.assertIn(b"cache hit", result.stderr)
        self.assertIn("x86-64-v2 -> Linux amd64 x86-64-v1", self.review("previous..last"))

    def test_no_cache_and_clean(self):
        self.command("build", "--no-cache")
        self.assertFalse((self.work / "cache").exists())
        self.command("build")
        self.source(RISK)
        self.command("build", "--no-cache")
        self.assertIn("no earlier authenticated build", self.review("--no-cache"))
        self.assertIn("proved -> retained", self.review())
        self.command("cache", "clean")
        self.assertIn("no earlier authenticated build", self.review())

    def test_failed_build_and_failed_publication_leave_baseline_intact(self):
        self.command("build")
        self.source("print(unknown)\n")
        self.command("build", status=1)
        self.command("build", "--diff", status=1)
        self.source(RISK)
        self.command("build", "-o", "missing/program", status=1)
        self.assertIn("proved -> retained", self.review())

    def test_layout_threshold_includes_padding(self):
        shape = "struct Shape {\n    int64 first\n    int64 second\n}\nprint(4)\n"
        self.source(shape)
        self.command("build")
        self.source(shape.replace("int64 second", "int64 second\n    bool third"))
        result = self.review()
        self.assertIn("type main.q::Shape  layout  record, 16 bytes, alignment 8 -> record, 24 bytes", result)
        self.assertIn("copy threshold  <= 16 bytes -> > 16 bytes", result)
        self.assertIn("field 3 third  bool, offset 16", result)

    def test_contracts_ceiling_and_signature(self):
        baseline = "f(int n) heap(512) requires n > 0 ensures result >= n { return n }\nprint(f(3))\n"
        self.source(baseline)
        self.command("build")
        self.source(baseline.replace("512", "1024").replace("requires n > 0 ", "").replace(">= n", ">= 0"))
        changes = self.review()
        self.assertIn("heap ceiling  runtime 512 bytes -> runtime 1024 bytes", changes)
        self.assertIn("- function main.q::f  requires #1  requires n > 0", changes)
        self.assertIn("ensures #1  ensures result >= n -> ensures result >= 0", changes)
        self.source("f(str n) { return n }\nprint(f(\"hi\"))\n")
        self.assertIn("signature  (int n) -> inferred -> (str n) -> inferred", self.review())

    def test_generic_instance_counts_and_stable_names(self):
        base = "id(n) { return n }\nprint(id(1))\n"
        self.source(base)
        self.command("build")
        self.source("\n\n" + base.replace("return n", "return    n"))
        self.assertIn("No changes", self.review())
        self.source(base + 'print(id("new"))\n')
        result = self.review()
        self.assertIn("function main.q::id  instances  1 -> 2", result)
        self.assertIn("instance main.q::id(str)", result)
        self.assertNotIn("- instance main.q::id(int)", result)

    def test_deployment_changes_are_distinct_from_program_changes(self):
        self.source("int identity(int x) { return x }\n")
        self.command("build", "--lib", "shared", "main.q", "-o", "libid.so")
        result = self.review("--lib", "archive", "main.q")
        self.assertIn("deployment  shared library -> archive library", result)
        self.assertFalse((self.work / "libmain.a").exists())

    def test_assertions_survive_deferred_body_restoration(self):
        source = "step(int n) { prove assert 2 + 2 == 4\nreturn n }\nprint(step(3))\n"
        self.source(source)
        self.command("build")
        self.source(source.replace("step(3)", "step(7)"))
        self.assertIn("No changes", self.review())
        self.command("build")
        self.source(source.replace("prove assert", "assert"))
        self.assertIn("assertion #1  prove assert 2 + 2 == 4 -> assert 2 + 2 == 4", self.review())

    def test_generated_providers_have_stable_distinct_identities(self):
        source = """read() { return rand() }
apply (rand = () { return 5 }) { print(read()) }
apply (rand = () { return 7 }) { print(read()) }
"""
        self.source(source)
        lines = [line for line in self.review().splitlines() if "instance main.q::main()  call #" in line]
        labels = [line.split(" [rand=")[1].split("]")[0] for line in lines]
        self.assertEqual(len(set(labels)), 2)
        self.command("build")
        self.source("\n\n" + source.replace("return 5", "return   5"))
        self.assertIn("No changes", self.review())
        self.source(source.splitlines()[0] + "\nprint(read())\n")
        self.assertIn("instances  2 -> 1", self.review())

    def test_explicit_target_affects_decisions_even_at_default_level(self):
        self.command("build")
        result = self.review("--target=v3")
        self.assertIn("target selection  default -> explicit", result)
        self.assertNotIn("Linux amd64 x86-64-v3", result)

    def test_cpu_profiles_distinguish_guarded_and_static_instances(self):
        self.source("""bits(int n) target(v3, default) { return popcount(n) }
print(bits(7), dispatch(v3, default) { popcount(15) })
""")
        result = self.review()
        self.assertIn("targets  v3, default", result)
        self.assertIn("dispatch #1  v3, default", result)
        self.assertIn("[target=v3]  lowering #1  popcnt", result)
        self.assertIn("[target=default]  lowering #1  scalar bit count", result)
        self.command("build")
        change = self.review("--target=v3")
        self.assertIn("- instance main.q::main()  CPU test #1  v3", change)
        self.assertIn("-> direct main.q::bits(int) [target=v3,static]", change)

    def test_branch_activity_changes_reachability_and_retained_checks(self):
        source = "leaf() { print(3) }\nbridge() { if false { leaf() } }\nmain() { bridge() }\n"
        self.source(source)
        self.command("build")
        self.source(source.replace("false", "true"))
        result = self.review()
        self.assertIn("branch #1  jump only -> fallthrough only", result)
        self.assertIn("instance main.q::leaf()  reachable  no -> yes", result)
        self.assertIn("call #1  inactive direct main.q::leaf() -> direct main.q::leaf()", result)
        self.assertIn("check WriteFailed #1  inactive -> retained", result)

    def test_database_owner_changes_despite_identical_static_effects(self):
        source = """#import <db>
dataclass Item { int value }
shop = db.memory()
if false { shop.put("items", 8, Item(3)) }
"""
        self.source(source)
        self.command("build")
        self.source(source.replace("false", "true"))
        self.assertIn("+ instance main.q::main()  database route #1  write items, owner memory:main.q#1 via main",
                      self.review())

    def test_invalid_record_authentication_is_a_read_only_miss(self):
        self.command("build")
        entries = (self.work / "cache" / "quicksand").glob("qs-*.bin")
        record, = [path for path in entries if path.read_bytes()[32:36] == b"QSB\x02"]
        data = bytearray(record.read_bytes())
        data[-1] ^= 1
        record.write_bytes(data)
        self.source(RISK)
        before = self.state()
        result = self.review()
        self.assertIn("no earlier authenticated build", result)
        self.assertNotIn("proved -> retained", result)
        self.assertEqual(before, self.state())

    def test_local_database_effects_and_routes(self):
        self.source("#import <db>\ndataclass Item { int value }\nprint(1)\n")
        self.command("build")
        self.source("""#import <db>
dataclass Item { int value }
read_item(store) { return store.get(Item, 8).value }
shop = db.memory()
shop.put("items", 8, Item(3))
print(read_item(shop))
""")
        result = self.review()
        self.assertIn("db.read", result)
        self.assertIn("db.write", result)
        self.assertIn("read items, owner memory:main.q#1 via main -> read_item", result)

    def test_wrong_baseline_and_options_fail_closed(self):
        self.command("build")
        for args in [("--diff=previous..last",), ("--diff", "-o", "other"), ("--diff=",),
                     ("--diff=unknown",), ("--diff", "--diff"), ("--diff=a..b..c",)]:
            with self.subTest(args=args):
                self.command("build", *args, status=1)
        self.assertFalse((self.work / "other").exists())

    def test_history_corruption_is_a_miss_and_never_used_as_evidence(self):
        self.command("build")
        entries = (self.work / "cache" / "quicksand").glob("qs-*.bin")
        history, = [path for path in entries if path.read_bytes()[32:36] == b"QSH\x01"]
        data = bytearray(history.read_bytes())
        data[-1] ^= 1
        history.write_bytes(data)
        self.source(RISK)
        self.assertIn("no earlier authenticated build", self.review())
        self.assertEqual(history.read_bytes(), data)

    def test_concurrent_readers_observe_identical_authenticated_records(self):
        self.command("build")
        self.source(RISK)
        before = self.state()
        expected = self.review()
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            for change in pool.map(self.review, ["-j1", "-j2", "-j3", "-j4"] * 2):
                self.assertEqual(change, expected)
        self.assertEqual(self.state(), before)


@unittest.skipUnless(shutil.which("git"), "local Git is required for revision comparisons")
class RevisionCase(CompilerCase):
    def setUp(self):
        super().setUp()
        self.git("init", "-q")
        self.source("print(working_copy_only)\n")

    def git(self, *args, data=b""):
        environment = {name: value for name, value in os.environ.items() if not name.startswith("GIT_")}
        environment.update(GIT_AUTHOR_NAME="Fixture", GIT_COMMITTER_NAME="Fixture",
                           GIT_AUTHOR_EMAIL="fixture@example.invalid", GIT_COMMITTER_EMAIL="fixture@example.invalid",
                           GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
        return subprocess.run(
            ["git", *args], input=data, capture_output=True, cwd=self.work,
            env=environment, timeout=5, check=True
        ).stdout.strip().decode()

    def tree(self, files):
        rows = bytearray()
        for name, content in sorted(files.items()):
            if isinstance(content, dict):
                oid = self.tree(content)
                mode = "040000 tree"
            else:
                mode = "120000 blob" if isinstance(content, tuple) else "100644 blob"
                text = content[0] if isinstance(content, tuple) else content
                oid = self.git("hash-object", "-w", "--stdin", data=text.encode())
            rows.extend(f"{mode} {oid}\t{name}\0".encode())
        return self.git("mktree", "-z", data=rows)

    def revision(self, files, name):
        commit = self.git("commit-tree", self.tree(files), data=b"fixture\n")
        self.git("update-ref", "refs/heads/" + name, commit)
        return commit


class RevisionReviewTests(RevisionCase):
    def compare(self, revisions="old..new", status=0):
        return self.command("build", "--diff", revisions, status=status)

    def test_tree_level_comparison_uses_historical_nested_imports(self):
        entry = '#from "lib/nested/value.q" import f\nprint(f(4))\n'
        public = '#from "../base.q" import plus\nf(int n) { return plus(n) }\n'
        for name, formula in [("old", "n + 1"), ("new", "n + 2147483647")]:
            self.revision({
                "main.q": entry,
                "lib": {"nested": {"value.q": public}, "base.q": "plus(int n) { return " + formula + " }\n"}
            }, name)
        original = {f: f.stat().st_mtime_ns for f in self.work.rglob("*") if f.is_file()}
        result = self.compare().stdout.decode()
        self.assertIn("lib/base.q::plus(int)  check IntegerOverflow #1  proved -> retained", result)
        self.assertEqual(original, {f: f.stat().st_mtime_ns for f in self.work.rglob("*") if f.is_file()})
        self.assertFalse((self.work / "main").exists())
        self.assertFalse((self.work / "lib").exists())
        self.assertFalse((self.work / "cache").exists())

    def test_git_tags_and_exact_object_names(self):
        old = self.revision({"main.q": BASE}, "old")
        self.git("update-ref", "refs/tags/v1.0", old)
        new = self.revision({"main.q": RISK}, "new")
        self.git("update-ref", "HEAD", new)
        self.assertIn(b"proved -> retained", self.compare("v1.0..HEAD").stdout)
        self.assertIn(b"retained -> proved", self.compare(new + ".." + old).stdout)

    def test_no_fallback_to_working_tree_or_symlinks(self):
        self.revision({"main.q": BASE}, "old")
        (self.work / "dep.q").write_text("f() { return 8 }\n")
        entry = '#from "dep.q" import f\nprint(f())\n'
        self.revision({"main.q": entry}, "new")
        self.assertIn(b"absent from", self.compare(status=1).stderr)
        self.revision({"main.q": entry, "dep.q": ("target.q",), "target.q": "f() { return 8 }\n"}, "new")
        self.assertIn(b"regular source blob", self.compare(status=1).stderr)
        self.revision({"main.q": '#from "../dep.q" import f\nprint(f())\n'}, "new")
        self.assertIn(b"outside the workspace", self.compare(status=1).stderr)

    def test_filters_are_never_invoked(self):
        self.git("config", "filter.audit.smudge", "touch unwanted")
        self.git("config", "filter.audit.clean", "touch unwanted")
        (self.work / ".gitattributes").write_text("*.q filter=audit\n")
        self.revision({"main.q": BASE}, "old")
        self.revision({"main.q": RISK}, "new")
        self.compare()
        self.assertFalse((self.work / "unwanted").exists())

    def test_invalid_revision_is_rejected(self):
        self.revision({"main.q": BASE}, "old")
        for invalid in ["missing..old", "old..does-not-exist", "old..--help", "old..new:main.q",
                        "old..bad name", "old..new$extra"]:
            with self.subTest(invalid=invalid):
                self.compare(invalid, status=1)
        self.assertFalse((self.work / "cache").exists())
