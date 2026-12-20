import json

from support import CompilerCase


CHOICE = """union Mode { Empty(); Ready(int n); Down(); Later() }
choose(Mode m) {
    return match m {
        Ready(k) if k > 0 => k
        Empty() | Down() => -1
        _ => -9
    }
}
test "modes" {
    assert choose(Empty()) == -1
    assert choose(Ready(2)) == 2
    assert choose(Ready(-2)) == -9
    assert choose(Later()) == -9
}
"""


class MatchCoverage(CompilerCase):
    def report(self, *flags, stdin=b""):
        result = self.command("cover", "--format=json", *flags, stdin=stdin)
        return json.loads(result.stdout)["coverage"]

    def counts(self, rows, kind, line=None):
        return {r["outcome"]: r["hits"] for r in rows
                if r["kind"] == kind and (line is None or r["line"] == line)}

    def test_catch_all_preserves_actual_tag_and_guard_order(self):
        self.source(CHOICE)
        self.command("test")
        for flags in [(), (), ("--no-cache",), ("--target=v1",)]:
            rows = self.report(*flags)
            self.assertEqual(self.counts(rows, "variant"), {"Empty": 1, "Ready": 2, "Down": 0, "Later": 1})
            self.assertEqual(self.counts(rows, "guard", 4), {"true": 1, "false": 1})
            self.assertEqual(self.counts(rows, "arm_variant", 4), {"Ready": 1})
            self.assertEqual(self.counts(rows, "arm_variant", 5), {"Empty": 1, "Down": 0})
            self.assertEqual(self.counts(rows, "arm_variant", 6), {"Ready": 1, "Later": 1})
            self.assertEqual([r["hits"] for r in rows if r["kind"] == "arm"], [1, 1, 2])

    def test_sql_evidence_belongs_to_the_matching_arm(self):
        self.source(CHOICE)
        self.report()
        sql = "select outcome,hits,witness from coverage where kind = 'arm_variant' and line=5 order by outcome"
        values = json.loads(self.command("query", "--format=json", sql).stdout)
        self.assertEqual(values, [{"outcome": "Down", "hits": 0, "witness": None},
                                  {"outcome": "Empty", "hits": 1, "witness": "main.q::test:modes"}])

    def test_unchanged_cold_arm_and_unreached_guard_are_visible(self):
        self.source(CHOICE.replace("choose(Ready(2)) == 2", "choose(Empty()) == -1")
                         .replace("choose(Ready(-2)) == -9", "choose(Down()) == -1"))
        rows = self.report()
        self.assertEqual(self.counts(rows, "guard"), {"true": 0, "false": 0})
        self.assertEqual(self.counts(rows, "arm", 4), {"taken": 0})
        self.assertEqual(self.counts(rows, "arm_variant", 6), {"Ready": 0, "Later": 1})

    def test_empty_and_unselected_arm_bodies_still_count(self):
        self.source("""test "simple" {
    for i in 0..4 {
        match i {
            2 => {}
            9 => {}
            _ => {}
        }
    }
}
""")
        rows = self.report()
        self.assertEqual([r["hits"] for r in rows if r["kind"] == "arm"], [1, 0, 4])
        self.assertFalse(self.counts(rows, "variant"))

    def test_sparse_signed_unsigned_and_offset_tags(self):
        choices = [
            ("int8", (-128, 127, -1, 2)),
            ("uint16", (65535, 9, 17, 1026)),
            ("int32", (0, 7, -1234567, 2000000000)),
            ("int64", (-(1 << 63), -3, -1, (1 << 63) - 1)),
            ("uint64", ((1 << 64) - 1, 50, (1 << 64) - 9, 0)),
            ("uint32", (1000000000, 1000000001, 1000000002, 1000000003)),
        ]
        for ty, tags in choices:
            with self.subTest(ty=ty):
                variants = ["Empty()", "Ready(int n)", "Down()", "Later()"]
                body = "; ".join(f"{v} = {n}" for v, n in zip(variants, tags))
                self.source(f"{ty} union Mode {{ {body} }}\n" + CHOICE.split("\n", 1)[1])
                self.command("test")
                rows = self.report()
                self.assertEqual(self.counts(rows, "variant"), {"Empty": 1, "Ready": 2, "Down": 0, "Later": 1})
                self.assertEqual(self.counts(rows, "arm_variant", 6), {"Ready": 1, "Later": 1})

    def test_sixty_four_tags_cross_counter_and_summary_boundaries(self):
        names = [f"Tag{i}" for i in range(64)]
        union = "; ".join(f"{name}()" for name in names)
        visits = list(range(64)) + [0, 31, 63, 63]
        calls = "\n".join(f"take({names[i]}())" for i in visits)
        self.source(f"""union Tag {{ {union} }}
take(Tag t) {{ match t {{ _ => print(1) }} }}
test "tags" {{
{calls}
}}
""")
        rows = self.report()
        expected = {name: visits.count(i) for i, name in enumerate(names)}
        self.assertEqual(self.counts(rows, "variant"), expected)
        self.assertEqual(self.counts(rows, "arm_variant"), expected)
        self.assertEqual(self.counts(rows, "arm"), {"taken": len(visits)})

    def test_nested_payload_bit_packing_preserves_both_tags(self):
        self.source("""union Leaf { Left(); Middle(int n); Right() }
union Outer { Number(int n); Nested(Leaf x) }
inspect(Outer p) {
    return match p {
        Nested(x) => match x {
            Middle(k) => k
            _ => -1
        }
        Number(n) => n
    }
}
test "nested" {
    assert inspect(Nested(Middle(17))) == 17
    assert inspect(Nested(Left())) == -1
    assert inspect(Nested(Right())) == -1
    assert inspect(Number(11)) == 11
}
""")
        rows = self.report()
        self.assertEqual(self.counts(rows, "variant", 4), {"Number": 1, "Nested": 3})
        self.assertEqual(self.counts(rows, "variant", 5), {"Left": 1, "Middle": 1, "Right": 1})
        self.assertEqual(self.counts(rows, "arm_variant", 7), {"Left": 1, "Right": 1})

    def test_private_imported_tags_are_inaccessible_in_reports(self):
        (self.work / "library.q").write_text("""union Item { Public(); private Secret(); Another() }
create() { return Secret() }
""")
        self.source("""#from "library.q" import create
test "privacy" { match create() { _ => assert true } }
""")
        rows = self.report()
        self.assertEqual(self.counts(rows, "arm"), {"taken": 1})
        self.assertFalse(self.counts(rows, "variant"))
        self.assertNotIn("Secret", json.dumps(rows))

    def test_guards_and_subjects_are_evaluated_once(self):
        self.source("""union Mode { On(int value); Off() }
subject() { print(1); return On(4) }
gate(int value) { print(value); return value > 4 }
test "visit" {
    match subject() {
        On(x) if gate(x) => assert false
        _ => print(2)
    }
}
""")
        ordinary = self.command("test").stdout
        result = self.command("cover", "--format=json")
        self.assertEqual(ordinary, b"1\n4\n2\nPASS visit\n")
        self.assertIn(ordinary, result.stderr)
        rows = json.loads(result.stdout)["coverage"]
        self.assertEqual(self.counts(rows, "guard"), {"true": 0, "false": 1})
        self.assertEqual(self.counts(rows, "arm_variant", 7), {"On": 1, "Off": 0})

    def test_register_pins_preserve_state_and_frame(self):
        self.source("""union Shape { Box(); Circle(); Line() }
visit(Shape s) {
    ebx int a = 27
    r12d int b = 31
    match s {
        Box() | Circle() => { a++; b++ }
        _ => { a--; b-- }
    }
    print(a, b)
    release a
    release b
}
test "pins" { visit(Line()); visit(Box()) }
""")
        ordinary = self.command("test").stdout
        result = self.command("cover", "--format=json")
        self.assertEqual(ordinary, b"26 30\n28 32\nPASS pins\n")
        self.assertIn(ordinary, result.stderr)
        rows = json.loads(result.stdout)["coverage"]
        self.assertEqual(self.counts(rows, "variant"), {"Box": 1, "Circle": 0, "Line": 1})

    def test_result_arms_count_success_error_and_absence(self):
        self.source("""test "records" {
    for i in 0..2 {
        match read_line(stdin, max=3) {
            ok(_) => {}
            err(TooLong _) => {}
            none => {}
        }
    }
}
""")
        rows = self.report(stdin=b"yes\nlong\n")
        self.assertEqual([r["hits"] for r in rows if r["kind"] == "arm"], [1, 1, 1])

    def test_result_wildcard_reads_the_tag_only_on_success(self):
        self.source("""union Mode { Empty(); Item(int n) }
attempt(int n) {
    if n < 0 { err("unavailable") }
    if n == 0 { return Empty() }
    return Item(n)
}
test "wildcard" {
    for i in -1..2 {
        match attempt(i) {
            _ => {}
        }
    }
}
""")
        self.command("test")
        rows = self.report()
        self.assertEqual(self.counts(rows, "variant", 9), {"Empty": 1, "Item": 2})
        self.assertEqual(self.counts(rows, "arm_variant", 10), {"Empty": 1, "Item": 2})
        self.assertEqual(self.counts(rows, "arm", 10), {"taken": 4})
        self.assertEqual(self.counts(rows, "result", 10), {"recovered": 1})

    def test_result_match_does_not_treat_ok_as_recovered(self):
        self.source("""union Mode { A(); B() }
test "success" {
    match A() {
        _ => {}
    }
}
""")
        rows = self.report()
        self.assertEqual(self.counts(rows, "arm_variant", 4), {"A": 1, "B": 0})
        self.assertEqual(self.counts(rows, "result", 4), {"recovered": 0})

    def test_inline_specialization_and_unrolled_callers_keep_their_site(self):
        source = CHOICE.replace("choose(Mode m)", "inline choose(Mode m)")
        source = source[:source.index('test "modes"')] + """test "repeated" {
    unroll(4) for i in 0..8 {
        assert choose(Ready(i + 1)) == i + 1
    }
}
"""
        self.source(source)
        rows = self.report()
        self.assertEqual(self.counts(rows, "variant"), {"Empty": 0, "Ready": 9, "Down": 0, "Later": 0})
        self.assertEqual(self.counts(rows, "guard"), {"true": 9, "false": 0})
