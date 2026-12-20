import json

from test_build_diff import BASE, RISK, RevisionCase


class HistoricalQueryTests(RevisionCase):
    def query(self, sql, *params, flags=()):
        result = self.command("query", *flags, "--format", "json", sql, *params)
        return [list(row.values()) for row in json.loads(result.stdout)]

    def reject_history(self, sql, *params, flags=()):
        result = self.command("query", *flags, "--format", "json", sql, *params, status=1)
        self.assertEqual(result.stdout, b"")
        return result.stderr.decode()

    def test_historical_project_does_not_require_current_sources(self):
        self.revision({"main.q": BASE}, "old")
        self.path.unlink()
        sql = "select name, can_panic(name) from functions as of 'old' order by name"
        self.assertEqual(self.query(sql), [["increment", False], ["main", False]])
        self.assertEqual(self.query(sql, flags=("--no-update",)), [["increment", False], ["main", False]])
        self.assertFalse(self.path.exists())
        self.assertFalse((self.work / "main").exists())
        self.assertIn("no saved query index", self.reject_history("select 1", flags=("--no-update",)))

    def test_effects_source_and_type_lookup_follow_each_side(self):
        self.revision({"main.q": BASE}, "old")
        self.revision({"main.q": RISK}, "new")
        query = """select a.symbol, can_panic(a.symbol), can_panic(b.symbol),
                          source(a.span), source(b.span), type_of(a.span), type_of(b.span)
                   from functions as of 'old' as a join functions as of 'new' b using(symbol)
                   where a.name='increment'"""
        rows = self.query(query)
        self.assertEqual(rows[0][:3], ["main.q::increment", False, True])
        self.assertEqual(rows[0][3], rows[0][4])
        self.assertIn("return n + 1", rows[0][3])
        self.assertNotIn("panic", rows[0][5])
        self.assertIn("panic", rows[0][6])
        self.assertEqual(self.query(query, flags=("--no-update",)), rows)

    def test_relative_revisions_and_shadowed_table_names(self):
        parent = self.revision({"main.q": BASE}, "old")
        child = self.git("commit-tree", self.tree({"main.q": RISK}), "-p", parent, data=b"fixture\n")
        self.git("update-ref", "HEAD", child)
        sql = """with functions as (select symbol from functions as of 'HEAD~1')
                 select can_panic(symbol) from functions where symbol='main.q::increment'"""
        self.assertEqual(self.query(sql), [[False]])
        self.assertEqual(self.query(sql, flags=("--no-update",)), [[False]])
        self.assertIn("no saved query index", self.reject_history("select 1", flags=("--no-update",)))

    def test_same_span_resolves_the_type_of_each_revision(self):
        self.revision({"main.q": "id(x) { return x }\nprint(id(1))\n"}, "old")
        self.revision({"main.q": 'id(x) { return x }\nprint(id("word"))\n'}, "new")
        self.assertEqual(self.query("""select type_of(a.span), type_of(b.span), source(a.span), source(b.span)
            from exprs as of 'old' a join exprs as of 'new' b on a.span=b.span where a.function='id'"""),
            [["int", "str", "x", "x"]])

    def test_alias_and_cte_sources_with_identical_offsets(self):
        old = "value() { return 1 }\nprint(value())\n"
        new = old.replace("1", "9")
        self.revision({"main.q": old}, "old")
        self.revision({"main.q": new}, "new")
        rows = self.query("""with older as (select symbol, span from functions as of 'old')
            select a.span=b.span, source(a.span), source(b.span)
            from older a join functions as of $1 b using(symbol) where b.name='value'""", "new")
        self.assertEqual(rows, [[True, old.splitlines()[0], new.splitlines()[0]]])
        self.assertEqual(self.query("select name from functions as of 'new' where grep('return 9')"), [["value"]])

    def test_join_with_working_tree_uses_live_cache_separately(self):
        self.revision({"main.q": BASE}, "old")
        self.source(RISK)
        sql = """select can_panic(a.symbol), can_panic(b.symbol)
                 from functions as of 'old' a join functions b on a.symbol=b.symbol
                 where b.name='increment'"""
        self.assertEqual(self.query(sql), [[False, True]])
        self.source(BASE)
        self.assertEqual(self.query(sql, flags=("--no-update",)), [[False, True]])
        self.assertEqual(self.query(sql), [[False, False]])

    def test_call_closure_per_revision_with_reverse_lookup(self):
        first = "inner() { print(1) }\nouter() { inner() }\nouter()\n"
        second = first.replace("inner() }", "print(2) }")
        self.revision({"main.q": first}, "old")
        self.revision({"main.q": second}, "new")
        self.assertEqual(self.query("""select a.depth, a.path, b.depth from calls+ as of 'old' a
            left join calls* as of 'new' b using(caller,callee)
            where a.caller='main' order by a.depth"""),
            [[1, ["main", "outer"], 1], [2, ["main", "outer", "inner"], None]])
        self.assertEqual(self.query("select caller from calls+ as of $1 where callee='inner' order by depth",
                                    "old"), [["outer"], ["main"]])

    def test_ref_movement_changes_identity_and_reuses_cached_objects(self):
        first = self.revision({"main.q": BASE}, "topic")
        sql = "select can_panic(name) from functions as of $1 where name='increment'"
        self.assertEqual(self.query(sql, "topic"), [[False]])
        self.assertEqual(self.query(sql, first, flags=("--no-update",)), [[False]])
        self.revision({"main.q": RISK}, "topic")
        self.assertIn("no saved query index", self.reject_history(sql, "topic", flags=("--no-update",)))
        self.assertEqual(self.query(sql, "topic"), [[True]])
        plan = self.query("explain select name from functions as of $1", first)
        self.assertTrue(any(f"functions as of {first}" in row for row in plan))

    def test_corruption_no_cache_and_clean(self):
        self.revision({"main.q": BASE}, "old")
        sql = "select count(*) from functions as of 'old'"
        self.assertEqual(self.query(sql, flags=("--no-cache",)), [[2]])
        self.assertFalse((self.work / "cache").exists())
        self.reject_history(sql, flags=("--no-update",))
        self.assertFalse((self.work / "cache").exists())
        self.assertEqual(self.query(sql), [[2]])
        record, = [f for f in (self.work / "cache").rglob("*.bin") if f.read_bytes()[32:36] == b"QSIX"]
        data = record.read_bytes()
        record.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
        self.reject_history(sql, flags=("--no-update",))
        self.assertEqual(self.query(sql), [[2]])
        self.command("cache", "clean")
        self.reject_history(sql, flags=("--no-update",))

    def test_missing_invalid_and_excessive_revisions(self):
        self.revision({"main.q": BASE}, "old")
        for suffix in ["missing", "old:main.q", "old..new", "HEAD@{1}", "old; exit", "-help", ""]:
            with self.subTest(suffix=suffix):
                self.reject_history("select * from functions as of $1", "--", suffix)
        for sql in ["select * from functions as of 1", "select * from calls+ as of $2",
                    "select * from unknown as of 'old'", "select * from functions as of $0"]:
            with self.subTest(sql=sql):
                self.reject_history(sql)
        many = " union all ".join(f"select name from functions as of 'v{i}'" for i in range(9))
        self.assertIn("at most eight", self.reject_history(many))
        self.assertFalse((self.work / "cache").exists())

    def test_nested_imports_and_unusual_paths(self):
        self.revision({
            "src": {"main.q": '#from "nested/helper.q" import use\nprint(use())\n',
                    "nested": {"helper.q": '#from "../a[1].q" import f\nuse() { return f() }\n'},
                    "a[1].q": "f() { return 4 }\n", "a1.q": "wrong() { return 0 }\n"}
        }, "old")
        sql = "select name from functions as of 'old' order by name"
        self.assertEqual(self.query(sql, flags=("--file", "src/main.q")), [["f"], ["main"], ["use"]])
        self.reject_history(sql, flags=("--file", "../main.q"))
        self.reject_history(sql, flags=("--file", str(self.work.parent / "other.q")))
        self.assertFalse((self.work / "src").exists())

    def test_historical_symlink_and_missing_imports_cannot_fall_back(self):
        entry = '#from "lib.q" import f\nprint(f())\n'
        (self.work / "lib.q").write_text("f() { return 1 }\n")
        self.revision({"main.q": entry}, "missing")
        self.revision({"main.q": entry, "lib.q": ("other.q",), "other.q": "f() { return 9 }\n"}, "link")
        self.revision({"main.q": '#from "../lib.q" import f\nprint(f())\n'}, "escape")
        sql = "select name from functions as of $1"
        self.assertIn("absent from", self.reject_history(sql, "missing"))
        self.assertIn("regular source blob", self.reject_history(sql, "link"))
        self.assertIn("outside the workspace", self.reject_history(sql, "escape"))

    def test_bare_repository_never_needs_a_checkout(self):
        self.git("init", "--bare", "-q", "repo.git")
        self.work = self.work / "repo.git"
        self.revision({"main.q": BASE}, "old")
        self.revision({"main.q": RISK}, "new")
        state = {p: p.stat().st_mtime_ns for p in self.work.rglob("*") if p.is_file()}
        self.assertEqual(self.query("select count(*) from functions as of 'old'", flags=("--no-cache",)), [[2]])
        diff = self.command("build", "--no-cache", "--diff", "old..new")
        self.assertIn(b"proved -> retained", diff.stdout)
        self.assertEqual(state, {p: p.stat().st_mtime_ns for p in self.work.rglob("*") if p.is_file()})

    def test_linked_worktree_uses_its_own_head_and_preserves_edits(self):
        first = self.revision({"main.q": BASE}, "old")
        second = self.revision({"main.q": RISK}, "new")
        self.git("update-ref", "HEAD", second)
        self.git("worktree", "add", "-q", "--detach", "linked", first)
        self.work = self.work / "linked"
        source = self.work / "main.q"
        source.write_text(RISK)
        self.assertEqual(self.query("select can_panic(name) from functions as of 'HEAD' where name='increment'"),
                         [[False]])
        self.assertIn(b"proved -> retained", self.command("build", "--diff", "HEAD..new").stdout)
        self.assertEqual(source.read_text(), RISK)
        self.assertTrue((self.work / ".git").is_file())
