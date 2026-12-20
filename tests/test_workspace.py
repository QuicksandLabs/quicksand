import json
import os
import subprocess

from support import CompilerCase, QS


class Workspace(CompilerCase):
    def file(self, name, text):
        path = self.work / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_text(text)
        return path

    def within(self, directory, *args, status=0):
        env = dict(os.environ, XDG_CACHE_HOME=str(self.work / "cache"), XDG_STATE_HOME=str(self.work / "state"))
        result = subprocess.run([QS, *args], cwd=directory, env=env, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, status, result.stderr.decode(errors="replace"))
        self.assertNotIn(b"Sanitizer", result.stderr)
        self.assertNotIn(b"runtime error:", result.stderr)
        return result

    def git(self, *args):
        env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
        env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
        subprocess.run(["git", *args], cwd=self.work, env=env, check=True, timeout=10, capture_output=True)

    def repository(self):
        self.git("init", "-q")
        self.git("config", "user.email", "test@example.invalid")
        self.git("config", "user.name", "test")

    def sample(self):
        self.file("shared/base/lib.q", "type Money = int\namount() { return 3 }")
        self.file("shared/contracts/lib.q", """
#from "workspace:shared/base" import Money, amount
struct Order { Money total }
order() { return Order(amount()) }
""")
        self.file("apps/report/main.q", """
#from "workspace:shared/contracts" import Order, order
Order item = order()
print(item.total)
""")
        self.file("tools/report/main.q", 'print("tools")')


class WorkspaceImports(Workspace):
    def test_nested_libraries_and_dirty_inputs(self):
        self.sample()
        self.assertEqual(self.command("run", "apps/report").stdout, b"3\n")
        self.assertEqual(self.command("run", "tools/report").stdout, b"tools\n")
        self.command("build", "apps/report")
        self.file("shared/base/lib.q", "type Money = int\namount() { return 13 }")
        self.assertEqual(self.command("run", "apps/report").stdout, b"13\n")
        self.assertEqual(self.command("run", "--no-cache", "apps/report/main.q").stdout, b"13\n")
        self.command("build", "apps/report")
        self.assertTrue((self.work / "apps/report/main").exists())
        self.assertFalse((self.work / "shared/base/lib").exists())
        self.assertFalse((self.work / "tools/report/main").exists())

    def test_qualified_private_and_public_exports(self):
        self.file("model/lib.q", """
private type Raw = int
private bake(Raw x) { return x }
unwrap(int x) { return bake(x) }
""")
        self.output('#import "workspace:model" as m\nprint(m.unwrap(12))', "12\n")
        self.reject('#import "workspace:model" as m\nprint(m.bake(3))', "private member")
        self.reject('#from "workspace:model" import Raw\nprint(0)', "no public")

    def test_member_paths_are_canonical_and_local(self):
        self.file("model/lib.q", "answer() { return 12 }")
        (self.work / "alias").symlink_to("model", target_is_directory=True)
        (self.work / "linked").mkdir()
        (self.work / "linked/lib.q").symlink_to("../model/lib.q")
        for name in ["", "/model", "../model", "./model", "model/", "model//child", "model/../model",
                     ".hidden", "vendor/model", "model/.git", "https://remote", "model\\x00"]:
            with self.subTest(name=name):
                response = self.command_with_member(name)
                self.assertIn(b"main.q:1:", response.stderr)
        for name in ["alias", "linked"]:
            with self.subTest(name=name):
                self.assertIn(b"symlink", self.command_with_member(name).stderr)
        for name in ["absent", "model/lib.q"]:
            with self.subTest(name=name):
                self.assertIn(b"cannot resolve workspace library", self.command_with_member(name).stderr)

    def command_with_member(self, name):
        self.source(f'#from "workspace:{name}" import answer\nprint(answer())')
        return self.command("check", status=1)

    def test_cross_project_and_nested_repository_rejected(self):
        self.file("lib/source.q", "answer() { return 1 }")
        self.file("lib/lib.q", '#from "source.q" import answer\nkey() { return answer() }')
        self.file("app1/main.q", '#from "../lib/source.q" import answer\nprint(answer())')
        result = self.command("check", "app1", status=1)
        self.assertIn(b"main.q:1:7", result.stderr)
        self.assertIn(b"crosses project boundary", result.stderr)
        (self.work / "app1/local.q").symlink_to("../lib/source.q")
        self.file("app1/main.q", '#from "local.q" import answer\nprint(answer())')
        self.assertIn(b"crosses project boundary", self.command("check", "app1", status=1).stderr)
        self.file("app1/main.q", '#from "workspace:lib" import key\nprint(key())')
        self.assertEqual(self.command("run", "app1").stdout, b"1\n")
        (self.work / "lib/.git").mkdir()
        self.assertIn(b"nested repository", self.command("run", "app1", status=1).stderr)

    def test_ownership_markers_invalidate_warm_results(self):
        self.source('#from "nested/helper.q" import value\nprint(value())')
        self.file("nested/helper.q", "value() { return 7 }")
        for marker in ["nested/lib.q", "nested/main.q", "nested/app/user/page.q", "nested/.git"]:
            with self.subTest(marker=marker):
                self.assertEqual(self.command("run").stdout, b"7\n")
                self.assertEqual(self.command("run").stdout, b"7\n")
                path = self.file(marker, "")
                fresh = self.command("run", "--no-cache", status=1)
                cached = self.command("run", status=1)
                self.assertEqual(fresh.stderr, cached.stderr)
                self.assertIn(b"main.q:1:", cached.stderr)
                path.unlink()
        self.assertEqual(self.command("run").stdout, b"7\n")

    def test_different_workspaces_never_share_import_resolutions(self):
        self.file("apps/tool/main.q", '#from "workspace:common" import get\nprint(get())')
        self.file("common/lib.q", "get() { return 1 }")
        self.file("apps/common/lib.q", "get() { return 2 }")
        self.assertEqual(self.command("run", "apps/tool").stdout, b"1\n")
        self.assertEqual(self.within(self.work / "apps", "run", "tool").stdout, b"2\n")
        self.assertEqual(self.command("run", "apps/tool").stdout, b"1\n")
        self.repository()
        self.assertEqual(self.within(self.work / "apps", "run", "tool").stdout, b"1\n")

    def test_ambiguous_owner_and_workspace_cycle_locations(self):
        self.file("a/lib.q", '#from "workspace:b" import b\na() { return b() }')
        self.file("b/lib.q", '#from "workspace:a" import a\nb() { return a() }')
        self.source('#from "workspace:a" import a\nprint(a())')
        result = self.command("check", status=1)
        self.assertIn(b"b/lib.q:1:7", result.stderr)
        self.assertIn(b"cyclic import", result.stderr)
        self.file("b/main.q", "print(3)")
        result = self.command("check", status=1)
        self.assertIn(b"a/lib.q:1:7", result.stderr)
        self.assertIn(b"conflicting entry points", result.stderr)

    def test_query_rebuilds_after_project_boundary_edit(self):
        self.source('#from "nested/helper.q" import value\nprint(value())')
        self.file("nested/helper.q", "value() { return 7 }")

        def diagnostics(*flags):
            result = self.command("query", "--format=json", *flags, "select message from diagnostics")
            return [row["message"] for row in json.loads(result.stdout)]

        self.assertEqual(diagnostics(), [])
        marker = self.file("nested/lib.q", "")
        self.assertTrue(any("project boundary" in text for text in diagnostics()))
        self.assertTrue(any("project boundary" in text for text in diagnostics("--no-update")))
        marker.unlink()
        self.assertEqual(diagnostics(), [])

    def test_history_uses_its_own_membership_and_project_contents(self):
        self.repository()
        self.sample()
        self.git("add", ".")
        self.git("commit", "-qm", "baseline")
        self.file("shared/base/main.q", "print(12)")
        self.file("shared/base/lib.q", "broken")
        sql = "select name from functions as of 'HEAD' order by name"
        result = self.command("query", "--file", "apps/report/main.q", "--format=json", sql)
        self.assertEqual([row["name"] for row in json.loads(result.stdout)], ["amount", "main", "order"])
        self.assertIn(b"conflicting entry points", self.command("check", "apps/report", status=1).stderr)

    def test_query_symbols_are_qualified_by_member(self):
        self.sample()
        sql = "select symbol from functions order by symbol"
        for member, expected in [
            ("apps/report", ["apps/report/main.q::main", "shared/base/lib.q::amount", "shared/contracts/lib.q::order"]),
            ("tools/report", ["tools/report/main.q::main"]),
        ]:
            with self.subTest(member=member):
                result = self.command("query", "--format=json", "--file", member, sql)
                self.assertEqual([row["symbol"] for row in json.loads(result.stdout)], expected)
        sql = "select symbol from functions where name='main'"
        result = self.within(self.work / "tools/report", "query", "--format=json", sql)
        self.assertEqual(json.loads(result.stdout), [{"symbol": "main.q::main"}])

    def test_explicit_rechecks_external_libraries_without_rewriting_them(self):
        self.sample()
        member = self.work / "apps/report/main.q"
        library = self.work / "shared/contracts/lib.q"
        original = library.read_bytes()
        member.write_text(member.read_text().replace("Order item", "item"))
        preview = self.command("explicit", member, "--level=2").stdout
        self.assertIn(b"Order item", preview)
        self.command("explicit", "apps/report", "--root", self.work, "--level=2", "--write")
        self.assertEqual(member.read_bytes(), preview)
        self.assertEqual(library.read_bytes(), original)
        self.assertEqual(self.command("run", member).stdout, b"3\n")
        self.command("explicit", member, "--out", "copy", status=1)
        self.assertFalse((self.work / "copy").exists())

    def test_patch_scopes_see_virtual_library_boundaries_without_writes(self):
        self.file("project/main.q", '#from "nested/value.q" import get\nprint(get())')
        source = self.file("project/nested/value.q", "get() { return 5 }")
        self.command("check", "--root", "project")
        args = ["check", "--root", "project", "--patch"]
        overlay = {"nested/lib.q": '#from "value.q" import get\nvalue() { return get() }'}
        result = self.command(*args, stdin=json.dumps(overlay).encode(), status=1)
        self.assertIn(b"project boundary", result.stderr)
        overlay["main.q"] = '#from "workspace:nested" import value\nprint(value())'
        self.command(*args, stdin=json.dumps(overlay).encode())
        overlay["nested/value.q"] = "get() { return missing() }"
        rejected = self.command(*args, stdin=json.dumps(overlay).encode(), status=1)
        self.assertIn(b"missing", rejected.stderr)
        self.assertFalse((self.work / "project/nested/lib.q").exists())
        self.assertEqual(source.read_text(), "get() { return 5 }")
        self.assertEqual(self.command("run", "--root", "project").stdout, b"5\n")


class WorkspaceSelection(Workspace):
    def test_default_root_build_selects_applications_and_checks_libraries(self):
        self.sample()
        first = self.command("build", "-j1")
        self.assertIn(b"cache hit", self.command("build", "apps/report", "--timings").stderr)
        self.assertIn(b"cache hit", self.command("check", "shared/base", "--timings").stderr)
        for path in ["apps/report/main", "tools/report/main"]:
            self.assertTrue((self.work / path).is_file())
        self.assertFalse((self.work / "shared/base/lib").exists())
        self.assertFalse((self.work / "shared/contracts/lib").exists())
        self.assertEqual(first.stderr.count(b"qs: selected"), 4)
        second = self.command("build", "-j4")
        self.assertEqual(first.stderr, second.stderr)
        self.assertFalse((self.work / "main").exists())
        self.assertEqual(self.command("run", "apps/report").stdout, b"3\n")
        self.assertEqual(self.command("run", "tools/report").stdout, b"tools\n")

    def test_working_directory_and_repository_boundaries(self):
        self.sample()
        child = self.work / "apps/report/src"
        child.mkdir()
        self.within(child, "run", status=1)
        self.assertEqual(self.within(child, "run", "--root", self.work).stdout, b"3\n")
        self.repository()
        self.assertEqual(self.within(child, "run").stdout, b"3\n")
        self.assertEqual(self.within(child, "run", "--root", self.work, "tools/report").stdout, b"tools\n")
        self.within(child, "build")
        self.assertTrue((self.work / "apps/report/main").exists())
        self.assertFalse((self.work / "tools/report/main").exists())
        self.assertEqual(self.within(child, "run", "--root=../../..").stdout, b"3\n")
        self.assertIn(b"cannot resolve workspace library",
                      self.within(child, "run", "--root", "../..", status=1).stderr)
        self.assertIn(b"outside the workspace", self.command("check", "--root", "apps/report",
                                                              self.work / "tools/report/main.q", status=1).stderr)

    def test_listing_uses_member_build_options(self):
        self.sample()
        all_listings = self.command("build", "--asm", "-j4").stdout
        apps = self.command("build", "--asm", "apps/report").stdout
        tools = self.command("build", "--asm", "tools/report").stdout
        self.assertTrue(apps)
        self.assertTrue(tools)
        self.assertEqual(all_listings, apps + tools)
        self.command("build", "--asm", "shared/base", status=1)

    def test_root_with_entry_does_not_build_unrelated_projects(self):
        self.sample()
        self.source('print("root")')
        self.file("apps/report/main.q", "broken source")
        self.command("build")
        self.assertTrue((self.work / "main").exists())
        self.assertFalse((self.work / "apps/report/main").exists())
        self.assertEqual(self.command("run").stdout, b"root\n")
        self.assertEqual(self.command("run", "tools/report").stdout, b"tools\n")
        self.assertIn(b"apps/report/main.q", self.command("check", "apps/report", status=1).stderr)

    def test_parallel_diagnostics_and_worker_error_collection(self):
        self.file("b/main.q", "print(unknown())")
        self.file("a/main.q", "print(unknown())")
        self.file("c/main.q", "print(3)")
        first = self.command("build", "--no-cache", "-j1", status=1)
        parallel = self.command("build", "--no-cache", "-j4", status=1)
        self.assertEqual(first.stderr, parallel.stderr)
        self.assertIn(b"a/main.q:1:", first.stderr)
        self.assertIn(b"b/main.q:1:", first.stderr)
        self.assertTrue((self.work / "c/main").exists())
        self.assertFalse((self.work / "a/main").exists())
        self.assertFalse((self.work / "cache").exists())

    def test_library_selection_and_conflicting_entries(self):
        self.file("shared/lib.q", "int id(int x) { return x }")
        self.command("build", "shared")
        self.assertFalse((self.work / "shared/lib").exists())
        self.assertIn(b"not runnable", self.command("run", "shared", status=1).stderr)
        self.command("build", "shared", "--lib", "shared")
        self.assertTrue((self.work / "shared/lib.so").exists())
        self.file("shared/main.q", "print(2)")
        for args in [("build",), ("check", "shared"), ("work", "graph")]:
            with self.subTest(args=args):
                self.assertIn(b"conflicting entry points", self.command(*args, status=1).stderr)
        self.assertEqual(self.command("run", "shared/main.q").stdout, b"2\n")

    def test_workspace_library_rejects_executable_statements_and_main(self):
        self.source('#from "workspace:shared" import get\nprint(get())')
        for source, problem in [
            ("main() {}\nget() { return 1 }", "cannot declare main"),
            ("print(1)\nget() { return 1 }", "top-level statement"),
        ]:
            with self.subTest(source=source):
                self.file("shared/lib.q", source)
                self.assertIn(problem, self.command("check", status=1).stderr.decode())
                self.assertIn(problem, self.command("check", "shared", status=1).stderr.decode())

    def test_workspace_tests_run_once_per_project(self):
        self.file("shared/lib.q", 'answer() { return 7 }\ntest "library" { print("library-test") }')
        self.file("consumer/main.q", """
#from "workspace:shared" import answer
test "app" { print("app-test", answer()) }
print("entry")
""")
        self.assertEqual(self.command("test", "consumer").stdout, b"app-test 7\nPASS app\n")
        serial = self.command("test", "-j1")
        parallel = self.command("test", "-j4")
        self.assertEqual(serial.stdout, b"app-test 7\nPASS app\nlibrary-test\nPASS library\n")
        self.assertEqual(serial.stdout, parallel.stdout)
        self.assertEqual(serial.stderr, parallel.stderr)

    def test_default_test_stream_larger_than_pipe(self):
        for name in ["a", "b"]:
            self.file(f"{name}/main.q", f'test "many" {{ for i in 1..20000 {{ print("{name}123") }} }}')
        result = self.command("test", "-j2")
        self.assertEqual(result.stdout, b"a123\n" * 20000 + b"PASS many\n" + b"b123\n" * 20000 + b"PASS many\n")

    def test_empty_workspace_and_unsupported_selectors(self):
        self.assertIn(b"no workspace members", self.command("build", status=1).stderr)
        for args in [
            ("work",), ("work", "list"), ("work", "graph", "--format=yaml"), ("work", "graph", "--root"),
            ("check", "--root", "missing"), ("check", "--root", ".", "--root", "."),
            ("build", "--since", "HEAD"), ("test", "--affected"), ("run", "--affected", "--since", "HEAD"),
            ("check", "source.q", "--affected", "--since", "HEAD"), ("check", "--since"),
            ("build", "--affected", "--since=HEAD", "-o", "answer"),
        ]:
            with self.subTest(args=args):
                result = self.command(*args, status=1)
                self.assertIn(b"error", result.stderr)
                self.assertFalse((self.work / "answer").exists())


class WorkspaceGraph(Workspace):
    def graph(self, *options):
        return json.loads(self.command("work", "graph", "--format", "json", *options).stdout)

    def test_direct_and_transitive_import_sites(self):
        self.sample()
        result = self.graph()
        self.assertEqual([(m["name"], m["kind"], m["entry"]) for m in result["members"]], [
            ("apps/report", "application", "apps/report/main.q"),
            ("shared/base", "library", "shared/base/lib.q"),
            ("shared/contracts", "library", "shared/contracts/lib.q"),
            ("tools/report", "application", "tools/report/main.q"),
        ])
        self.assertEqual(result["imports"], [
            {"from": "apps/report", "to": "shared/contracts", "file": "apps/report/main.q", "line": 2, "column": 7},
            {"from": "shared/contracts", "to": "shared/base", "file": "shared/contracts/lib.q",
             "line": 2, "column": 7},
        ])
        self.assertEqual(result["service_calls"], [])
        self.assertEqual(result["unresolved_http"], [])
        self.assertFalse((self.work / "cache").exists())
        self.assertFalse((self.work / "apps/report/main").exists())
        text = self.command("work", "graph").stdout
        self.assertIn(b"apps/report -> shared/contracts", text)
        self.assertIn(b"Service calls\n  none", text)

    def test_nested_local_import_and_comment_false_positives(self):
        self.file("app1/main.q", """
// #from "workspace:dead" import x
#import "src/helper.q" as h
print("#import <http>")
""")
        self.file("app1/src/helper.q", """
/* #import "workspace:missing" as no */
#import "workspace:shared" as s
show() { return s.answer() }
""")
        self.file("shared/lib.q", "answer() { return 9 }")
        result = self.graph()
        self.assertEqual(result["imports"], [
            {"from": "app1", "to": "shared", "file": "app1/src/helper.q", "line": 3, "column": 9},
        ])
        self.assertEqual(result["service_calls"], [])

    def test_skips_generated_vendored_nested_and_linked_directory_trees(self):
        self.file("actual/main.q", 'print("live")')
        for name in [".hidden", "vendor", "target", "dist", "generated", "dependencies", "node_modules",
                     "third_party", "build", "out", "cache"]:
            self.file(f"{name}/example/main.q", "broken")
        self.file("nested/repo/main.q", "broken")
        (self.work / "nested/repo/.git").mkdir()
        self.file("nested/worktree/main.q", "broken")
        self.file("nested/worktree/.git", "gitdir: ../../repo/.git")
        (self.work / "alias").symlink_to("actual", target_is_directory=True)
        (self.work / "recursive").symlink_to(".", target_is_directory=True)
        self.assertEqual([m["name"] for m in self.graph()["members"]], ["actual"])
        self.assertEqual(self.graph("--root", "actual")["members"][0]["name"], ".")
        self.command("check")

    def test_dune_discovery_and_http_are_separate_from_source_edges(self):
        self.file("shared/lib.q", "type Order = int")
        self.file("web/app/items/[id:int]/page.q", """
#import <http>
#from "workspace:shared" import Order
Html Page() { return <main>Sample</main> }
""")
        self.file("web/app/route.q", "route() {}")
        result = self.graph()
        self.assertEqual([(m["name"], m["kind"]) for m in result["members"]],
                         [("shared", "library"), ("web", "dune")])
        self.assertEqual(result["imports"][0]["to"], "shared")
        self.assertIsNone(result["service_calls"])
        self.assertEqual(result["unresolved_http"], [
            {"file": "web/app/items/[id:int]/page.q", "line": 2, "column": 10},
        ])
        self.assertIn(b"Dune", self.command("build", "web", status=1).stderr)
        self.file("web/main.q", "print(0)")
        self.assertIn(b"conflicting entry points", self.command("work", "graph", status=1).stderr)

    def test_graph_import_errors_keep_source_locations(self):
        self.file("first/lib.q", '#from "workspace:second" import two\none() { return 1 }')
        self.file("second/lib.q", '#from "workspace:first" import one\ntwo() { return 2 }')
        cycle = self.command("work", "graph", status=1)
        self.assertIn(b"second/lib.q:1:7", cycle.stderr)
        self.assertIn(b"cyclic import", cycle.stderr)
        self.file("first/lib.q", '#import "../second/lib.q" as x')
        self.assertIn(b"crosses project boundary", self.command("work", "graph", status=1).stderr)
        self.file("first/lib.q", '#from "workspace:missing" import x')
        self.assertIn(b"cannot resolve workspace library", self.command("work", "graph", status=1).stderr)
        self.assertFalse((self.work / "cache").exists())


class AffectedWorkspace(Workspace):
    def setUp(self):
        super().setUp()
        self.repository()
        self.sample()
        self.file("shared/base/tests/cases.dat", "one")
        self.file("apps/report/README.md", "# report\n")
        self.git("add", ".")
        self.git("commit", "-qm", "workspace baseline")

    def selection(self, command="check", *flags, status=0):
        result = self.command(command, "--affected", "--since", "HEAD", *flags, status=status)
        lines = result.stderr.decode(errors="replace").splitlines()
        names = [line.removeprefix("qs: selected ").split(" (", 1)[0] for line in lines
                 if line.startswith("qs: selected ")]
        self.assertEqual(names, sorted(set(names)))
        return names, result

    def test_clean_and_unknown_revisions(self):
        names, result = self.selection()
        self.assertEqual(names, [])
        self.assertIn(b"no affected", result.stderr)
        for revision in ["missing", "a..b", "--help", "HEAD^{tree}", "other:main.q"]:
            with self.subTest(revision=revision):
                result = self.command("check", "--affected", "--since", revision, status=1)
                self.assertNotIn(b"selected", result.stderr)

    def test_reverse_transitive_consumers_and_dirty_inputs(self):
        self.file("shared/base/lib.q", "type Money = int\namount() { return 8 }")
        names, result = self.selection("build", "-j4")
        self.assertEqual(names, ["apps/report", "shared/base", "shared/contracts"])
        self.assertIn(b"imports shared/base", result.stderr)
        self.assertIn(b"imports shared/contracts", result.stderr)
        self.assertIn(b"changed input shared/base/lib.q", result.stderr)
        self.assertTrue((self.work / "apps/report/main").exists())
        self.assertFalse((self.work / "tools/report/main").exists())
        self.assertEqual(self.selection()[0], names)
        self.assertEqual(self.command("run", "apps/report").stdout, b"8\n")

    def test_added_deleted_renamed_and_staged_assets(self):
        self.file("tools/report/untracked.q", "helper() { return 2 }")
        self.assertEqual(self.selection()[0], ["tools/report"])
        (self.work / "tools/report/untracked.q").unlink()
        (self.work / "apps/report/README.md").rename(self.work / "tools/report/README.md")
        self.git("add", "apps/report", "tools/report")
        self.assertEqual(self.selection()[0], ["apps/report", "tools/report"])
        (self.work / "shared/base/tests/cases.dat").unlink()
        self.assertEqual(self.selection()[0], ["apps/report", "shared/base", "shared/contracts", "tools/report"])

    def test_new_member_and_changed_consumer_edges(self):
        self.file("new/main.q", '#from "workspace:shared/base" import amount\nprint(amount())')
        self.assertEqual(self.selection()[0], ["new"])
        self.file("shared/base/extra.q", "get() { return 1 }")
        self.assertEqual(self.selection()[0], ["apps/report", "new", "shared/base", "shared/contracts"])
        self.file("apps/report/main.q", "print(1)")
        self.assertEqual(self.selection()[0], ["apps/report", "new", "shared/base", "shared/contracts"])

    def test_unattributable_input_expands_conservatively(self):
        self.file("README.md", "# shared policy\n")
        names, result = self.selection("check", "--no-cache")
        self.assertEqual(names, ["apps/report", "shared/base", "shared/contracts", "tools/report"])
        self.assertIn(b"unowned input README.md", result.stderr)
        self.assertFalse((self.work / "cache").exists())

    def test_broken_graph_cannot_silently_skip_affected_members(self):
        (self.work / "shared/base/lib.q").unlink()
        names, result = self.selection(status=1)
        self.assertIn("apps/report", names)
        self.assertIn("shared/contracts", names)
        self.assertIn(b"cannot resolve workspace library", result.stderr)
        self.assertIn(b"could not be established safely", result.stderr)

    def test_explicit_subtree_compares_repository_relative_inputs(self):
        self.file("tools/report/main.q", 'print("edited")')
        self.file("apps/report/test.q", "get() { return 1 }")
        names, result = self.selection("build", "--root=tools", "--no-cache")
        self.assertEqual(names, ["report"], result.stderr.decode(errors="replace"))
        self.assertIn(b"changed input report/main.q", result.stderr)
        self.assertTrue((self.work / "tools/report/main").exists())
        self.assertFalse((self.work / "apps/report/main").exists())

    def test_git_filters_are_never_invoked(self):
        self.git("config", "filter.audit.smudge", "touch unwanted")
        self.git("config", "filter.audit.clean", "touch unwanted")
        self.file(".gitattributes", "*.q filter=audit\n")
        self.file("tools/report/main.q", 'print("edited")')
        self.assertEqual(self.selection()[0], ["tools/report"])
        self.assertFalse((self.work / "unwanted").exists())

    def test_only_selected_test_members_run_with_current_dependencies(self):
        self.file("shared/base/lib.q", """
type Money = int
amount() { return 3 }
test "library" { print("library-test") }
""")
        self.git("add", "shared/base/lib.q")
        self.git("commit", "-qm", "library tests")
        source = self.work / "apps/report/main.q"
        source.write_text(source.read_text() + '\ntest "caller" { print(order().total) }')
        names, result = self.selection("test", "-j3")
        self.assertEqual(names, ["apps/report"])
        self.assertEqual(result.stdout, b"3\nPASS caller\n")
        self.file("shared/base/lib.q", (self.work / "shared/base/lib.q").read_text().replace("return 3", "return 8"))
        names, result = self.selection("test", "-j3")
        self.assertEqual(names, ["apps/report", "shared/base", "shared/contracts"])
        self.assertEqual(result.stdout.count(b"library-test"), 1)
        self.assertIn(b"8\nPASS caller\n", result.stdout)

    def test_timestamp_only_change_and_generated_outputs_are_not_inputs(self):
        source = self.work / "apps/report/main.q"
        stamp = source.stat()
        os.utime(source, ns=(stamp.st_atime_ns, stamp.st_mtime_ns + 1_000_000_000))
        self.command("build", "-j4")
        self.file("apps/report/build/ignored.q", "not source")
        self.file("tools/report/output.o", "build output")
        self.assertEqual(self.selection()[0], [])

    def test_incomplete_history_conservatively_selects_live_members(self):
        self.file("shared/base/lib.q", '#from "workspace:vanished" import key')
        self.git("add", "shared/base/lib.q")
        self.git("commit", "-qm", "old unresolved dependency")
        self.file("shared/base/lib.q", "type Money = int\namount() { return 3 }")
        names, result = self.selection()
        self.assertEqual(names, ["apps/report", "shared/base", "shared/contracts", "tools/report"])
        self.assertIn(b"could not be established safely", result.stderr)
