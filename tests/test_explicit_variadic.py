import json

from support import CompilerCase


class ExplicitVariadic(CompilerCase):
    def roundtrip(self, src, signature):
        self.source(src)
        reference = self.command("run").stdout
        for policy in [(), ("--observed",), ("--constraints",)]:
            with self.subTest(policy=policy):
                self.source(src)
                rendered = self.command("explicit", "--level", "all", *policy)
                self.assertIn(b"unverified", rendered.stderr)
                self.assertIn(signature.encode(), rendered.stdout)
                self.assertEqual(self.path.read_text(), src)
                self.source(rendered.stdout)
                self.assertEqual(self.command("run", "--no-cache").stdout, reference)
                repeated = self.command("explicit", "--level", "all", *policy)
                self.assertEqual(rendered.stdout, repeated.stdout)

    def test_positional_keyword_and_typed_rest_annotations(self):
        self.roundtrip("""show(...args) { print(args.len(), ...args) }
show()
show(1, true, "z")
""", "show(...args)")
        self.roundtrip("""show(...rest, bool flag=false, ..kw opts) { print(rest, flag, opts) }
show(1, 2, flag=true, timeout=3)
show("mixed")
""", "show(...rest, bool flag=false, ..kw opts)")
        self.roundtrip("""show(int ...xs) { print(xs) }
show(1, 2, 3)
show(...[4, 5])
""", "show(int ...xs)")

    def test_rest_forwarding_keeps_spread_and_instances(self):
        self.roundtrip("""relay(...args, ..kw opts) { print(...args, ...opts) }
relay("a", "b", sep="-")
relay(...(1, 2, 3))
""", "relay(...args, ..kw opts)")

    def test_variadic_coverage_and_joined_query(self):
        self.source("""count(...args) { return args.len() }
test "many" { assert count(10, "x", true) == 3 }
test "none" { assert count() == 0 }
""")
        report = json.loads(self.command("cover", "--format=json").stdout)
        instances = [r for r in report["coverage"] if r["name"] == "count" and r["kind"] == "instance"]
        self.assertEqual([r["hits"] for r in instances], [1, 1])
        self.assertEqual(len({r["identity"] for r in instances}), 2)
        sql = "select count(*) as n from coverage where kind='instance' and name='count' and hits=1"
        self.assertEqual(json.loads(self.command("query", "--format=json", sql).stdout), [{"n": 2}])
