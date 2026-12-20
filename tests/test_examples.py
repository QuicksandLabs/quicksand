import json

from support import CompilerCase
from test_notebook import cell


CLAMP = """clamp(int x, int low, int high) {
    if x < low { return low }
    if x > high { return high }
    return x
}

example "clamping a value" {
    y = clamp(15, 0, 10)
    print("example-only", y)
}

example "clamping and checking" {
    assert clamp(-5, 0, 10) == 0
}

test "ordinary" { assert clamp(7, 0, 10) == 7 }
print("normal")
"""


class Examples(CompilerCase):
    def test_opt_in_execution_and_cache_separation(self):
        self.source(CLAMP)
        ordinary = b"PASS ordinary\n"
        examples = b"example-only 10\nPASS clamping a value\nPASS clamping and checking\n" + ordinary
        self.command("check", "-Werror")
        self.command("build")
        self.assertNotIn(b"example-only", (self.work / "main").read_bytes())
        for extra in [(), (), ("--no-cache",)]:
            self.assertEqual(self.command("run", *extra).stdout, b"normal\n")
            self.assertEqual(self.command("test", *extra).stdout, ordinary)
            self.assertEqual(self.command("test", "--examples", *extra).stdout, examples)
            self.assertEqual(self.command("test", *extra).stdout, ordinary)
        self.command("run", "--examples", status=1)
        self.command("test", "--examples", "--examples", status=1)

    def test_namespaces_query_and_checked_snapshots(self):
        self.source('example() { return 13 }\nexample "main" { assert example() == 13 }\n'
                    'test "main" { print(41) }\nprint(example())')
        sql = "select name, kind, example_for, symbol from tests order by kind"
        data = self.command("query", "--format", "json", sql).stdout
        self.assertEqual(self.command("query", "--format", "json", "--no-update", sql).stdout, data)
        rows = json.loads(data)
        self.assertEqual([(r["name"], r["kind"], r["example_for"]) for r in rows],
                         [("main", "example", "example"), ("main", "test", None)])
        self.assertNotEqual(rows[0]["symbol"], rows[1]["symbol"])
        self.assertEqual(self.command("run").stdout, b"13\n")
        self.assertEqual(self.command("test").stdout, b"41\nPASS main\n")
        self.assertEqual(self.command("test", "--examples").stdout, b"PASS main\n41\nPASS main\n")

    def test_placement_is_checked(self):
        for leading in ["", "print(1)\n", 'test "a" {}\n', 'f() { return 3 }\nprint(f())\n']:
            with self.subTest(leading=leading):
                self.reject(leading + 'example "orphan" { print(9) }', "must follow a declaration")
        self.reject('f() {}\nprivate example "hidden" {}\nprint(3)', "visibility")
        self.reject('f() {}\nexample "same" {}\nexample "same" {}\nprint(3)', "duplicate")

    def test_invalid_examples_reject_all_build_commands(self):
        self.source(CLAMP.replace("print(\"example-only\", y)", "print(missing)"))
        for args in [("build",), ("run",), ("check",), ("test",), ("test", "--examples")]:
            with self.subTest(args=args):
                self.assertIn(b"missing", self.command(*args, status=1).stderr)
        self.assertFalse((self.work / "main").exists())

    def test_unhandled_outcomes_and_assertions_fail_only_in_examples(self):
        for action, reason in [
            ('return err("bad")', b"err"),
            ("return none", b"none"),
            ('panic("bad")', b"panic"),
            ("assert false", b"panic"),
        ]:
            with self.subTest(action=action):
                self.source('value() { return 7 }\nexample "bad" { ' + action + ' }\n'
                            'test "still runs" { assert value() == 7 }\nprint(1)')
                self.assertEqual(self.command("run").stdout, b"1\n")
                self.assertEqual(self.command("test").stdout, b"PASS still runs\n")
                result = self.command("test", "--examples", status=1)
                self.assertEqual(result.stdout, b"FAIL bad\nPASS still runs\n")
                self.assertIn(reason, result.stderr)

    def test_record_field_method_and_alias_examples(self):
        self.source("""type Count = int
example "alias" { Count n = 3; assert n == 3 }
struct Pair {
    int x
    example "field" { assert Pair(3).x == 3 }
    plus(int y) { return x + y }
    example "method" { assert Pair(4).plus(3) == 7 }
    test "member" { assert Pair(5).x == 5 }
}
example "record" { assert Pair(2).x == 2 }
union Choice { Empty, Val(int n) }
example "union" { value = Val(2); print("ok") }
print(Pair(2).plus(3))
""")
        self.assertEqual(self.command("run").stdout, b"5\n")
        self.assertEqual(self.command("test").stdout, b"PASS member\n")
        self.assertEqual(self.command("test", "--examples").stdout,
                         b"PASS alias\nPASS field\nPASS method\nPASS member\nPASS record\nok\nPASS union\n")

    def test_examples_see_private_names_in_their_own_files(self):
        helpers = self.work / "helper.q"
        helpers.write_text('private secret() { return 19 }\nexample "helper" { assert secret() == 19 }\n'
                           'answer() { return secret() }\n')
        self.source('#from "helper.q" import answer\nprint(answer())')
        self.assertEqual(self.command("run").stdout, b"19\n")
        self.assertEqual(self.command("test").stdout, b"")
        self.assertEqual(self.command("test", "--examples").stdout, b"PASS helper\n")
        helpers.write_text(helpers.read_text().replace("== 19", "== 18"))
        self.assertEqual(self.command("test").stdout, b"")
        self.assertEqual(self.command("test", "--examples", status=1).stdout, b"FAIL helper\n")

    def test_workspace_examples_run_once_per_member(self):
        for name, body in [
            ("shared/lib.q", 'answer() { return 11 }\nexample "shared" { assert answer() == 11 }'),
            ("app/main.q", '#from "workspace:shared" import answer\n'
                           'call() { return answer() }\nexample "app" { print(call()) }\nprint(8)'),
        ]:
            file = self.work / name
            file.parent.mkdir()
            file.write_text(body)
        self.assertEqual(self.command("test").stdout, b"")
        for jobs in ["-j1", "-j4"]:
            self.assertEqual(self.command("test", "--examples", jobs).stdout, b"11\nPASS app\nPASS shared\n")

    def test_notebook_examples_execute_with_tests(self):
        self.path = self.work / "examples.q.md"
        self.source(cell("setup", "value() { return 5 }") +
                    cell("demo", 'example "show" { print(value()) }') +
                    cell("entry", 'print("ran")'))
        self.assertEqual(self.command("run", self.path).stdout, b"ran\n")
        self.assertEqual(self.command("test", self.path).stdout, b"5\nPASS show\n")
        self.assertEqual(self.command("notebook", "run", self.path, "--fresh").stdout, b"5\nPASS show\nran\n")
        self.assertEqual(self.command("notebook", "run", self.path, "--cell", "demo", "--allow", "io.write").stdout,
                         b"5\nPASS show\n")

    def test_marker_change_rebuilds_typed_trace(self):
        self.source(CLAMP)
        sql = "select name, kind, example_for from tests order by name"
        for kind in ["example", "test", "example"]:
            self.source(CLAMP.replace('example "', kind + ' "'))
            cached = self.command("query", "--format=json", sql).stdout
            self.assertEqual(self.command("query", "--no-cache", "--format=json", sql).stdout, cached)
            for row in json.loads(cached)[:2]:
                self.assertEqual(row["kind"], kind)
                self.assertEqual(row["example_for"], "clamp" if kind == "example" else None)
