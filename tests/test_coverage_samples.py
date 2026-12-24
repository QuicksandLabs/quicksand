import json

from support import CompilerCase


SERIES = """observe(int x) {
    sim.track(x)
    sim.track(x < 3)
    sim.track((x, x < 3))
    target max(x) by x < 3 until 4
    target min(x) until 0
}
test "series" {
    for i in 0..8 { observe(i) }
}
observe(5)
"""


def bins(row):
    return dict(zip(row["samples"], row["frequencies"]))


class CoverageSamples(CompilerCase):
    def report(self, *flags, stdin=b""):
        raw = self.command("cover", "--format=json", *flags, stdin=stdin)
        data = json.loads(raw.stdout)
        for row in data.get("measurements", []):
            self.assertEqual(row["build"], data["build"])
            self.assertEqual(row["suite"], data["suite"])
            self.assertEqual(len(row["samples"]), len(row["frequencies"]))
            if row["hits"] is not None:
                self.assertEqual(sum(row["frequencies"]) + row["lost_samples"], row["hits"])
        return data

    def rows(self, *flags, stdin=b""):
        return self.report(*flags, stdin=stdin)["measurements"]

    def query(self, sql, *flags):
        result = self.command("query", "--format=json", *flags, sql)
        return json.loads(result.stdout)

    def test_repeated_numeric_boolean_and_correlated_samples(self):
        self.source(SERIES.replace("observe(i)", "observe(i); observe(i)"))
        self.command("test")
        for flags in [(), ("--target=v1",), ("--no-cache",)]:
            rows = self.rows(*flags)
            numeric, boolean, joint = [r for r in rows if r["kind"] == "track"]
            self.assertEqual((numeric["minimum"], numeric["maximum"]), ("0", "8"))
            self.assertEqual((numeric["hits"], numeric["finite"]), (18, 18))
            self.assertEqual(bins(numeric), {str(i): 2 for i in range(9)})
            self.assertEqual(bins(boolean), {"true": 6, "false": 12})
            self.assertEqual(joint["dimension"], "joint")
            self.assertEqual(bins(joint), {f"({i}, {str(i < 3).lower()})": 2 for i in range(9)})
            self.assertNotIn("(1, false)", joint["samples"])

    def test_native_eight_word_sample_packet_preserves_live_pins(self):
        self.source("""
union Mode { Off(); On(int data) }
noinline observe(int n,double real,Mode mode) {
    edi int x=n
    r8d int y=n+1
    a=n+2
    b=n+5
    c=n+6
    sim.track((x,y,a,n<0,real,mode,b,c))
    assert x==n && y==n+1
}
test "packet" { observe(-7,1.25,On(42)); observe(3,-2.5,Off()) }
""")
        for target in ("v1","v2","v3"):
            with self.subTest(target=target):
                row,=self.rows("--target="+target,"--no-cache")
                self.assertEqual(bins(row),{
                    "(-7, -6, -5, true, 1.25, On, -2, -1)":1,
                    "(3, 4, 5, false, -2.5, Off, 8, 9)":1,
                })
                self.assertEqual(row["hits"],2)

    def test_targets_do_not_stop_when_they_reach_the_bound(self):
        self.source(SERIES)
        rows = self.rows()
        maximum = {r["by_key"]: r for r in rows if r["direction"] == "max"}
        self.assertEqual(set(maximum), {None, "true", "false"})
        self.assertEqual(maximum[None]["best"], "8")
        self.assertEqual(maximum["false"]["best"], "8")
        self.assertEqual(maximum["true"]["best"], "2")
        self.assertFalse(maximum["true"]["reached"])
        self.assertTrue(maximum["false"]["reached"])
        self.assertEqual(maximum["true"]["threshold"], "4")
        self.assertEqual(maximum["false"]["witness"], "main.q::test:series")
        minimum, = [r for r in rows if r["direction"] == "min"]
        self.assertEqual(minimum["best"], "0")
        self.assertTrue(minimum["reached"])
        text = self.command("cover").stdout
        self.assertIn(b"by_key=true", text)
        self.assertIn(b"best=8 threshold=4 reached=true", text)

    def test_tuple_keys_keep_independent_witnesses_across_tests(self):
        self.source("""union Screen { Home(); Away() }
watch(int n, Screen screen, bool device) {
    target n by (screen, device) until 5
    target min(n) by (screen, device) until 2
}
test "alpha" { watch(8, Home(), false); watch(3, Away(), true) }
test "beta" { watch(1, Home(), false); watch(4, Home(), true) }
test "gamma" { watch(5, Away(), true); watch(9, Home(), false) }
""")
        rows = self.rows()
        self.assertEqual(len(rows), 8)
        maxes = {r["by_key"]: r for r in rows if r["direction"] == "max"}
        mins = {r["by_key"]: r for r in rows if r["direction"] == "min"}
        self.assertEqual(maxes[None]["hits"], 6)
        self.assertEqual(maxes[None]["missing_groups"], 0)
        self.assertEqual(maxes["(Home, false)"]["witness"], "main.q::test:gamma")
        self.assertEqual(mins["(Home, false)"]["witness"], "main.q::test:beta")
        self.assertEqual(mins["(Away, true)"]["witness"], "main.q::test:alpha")
        self.assertEqual(bins(maxes["(Home, false)"]), {"1": 1, "8": 1, "9": 1})
        self.assertTrue(maxes["(Away, true)"]["reached"])
        self.assertFalse(mins["(Away, true)"]["reached"])
        self.assertFalse(maxes["(Home, true)"]["reached"])
        self.assertNotIn("(Away, false)", mins)

    def test_all_integer_widths_use_exact_order_and_precision(self):
        for width in (8, 16, 32, 64):
            for signed in (True, False):
                kind = ("int" if signed else "uint") + str(width)
                low, high = -(1 << (width - 1)) if signed else 0, (1 << (width - signed)) - 1
                with self.subTest(kind=kind):
                    self.source(f"""point({kind} n) {{
    sim.track(n)
    target max(n) until {high}
    target min(n) until {low}
}}
test "extrema" {{ point({high}); point({low}); point(1); point({high}) }}
""")
                    rows = self.rows()
                    for row in rows:
                        self.assertEqual((row["minimum"], row["maximum"]), (str(low), str(high)))
                        self.assertEqual(row["samples"], [str(low), "1", str(high)])
                        self.assertEqual(row["frequencies"], [1, 1, 2])
                        if row["kind"] == "target":
                            self.assertTrue(row["reached"])
                            self.assertEqual(row["best"], row["threshold"])

    def test_nonfinite_floats_and_signed_zero(self):
        self.source("""point(double n) {
    sim.track(n)
    target n until 10.0
    target min(n) until -5.0
}
test "finite" { point(-0.0); point(-2.0); point(0.0); point(1.25) }
test "special" { point(1.0/0.0); point(-1.0/0.0); point(0.0/0.0); point(-(0.0/0.0)) }
""")
        rows = self.rows()
        for row in rows:
            self.assertEqual((row["finite"], row["minimum"], row["maximum"]), (4, "-2", "1.25"))
            self.assertEqual((row["nan_count"], row["positive_infinity"], row["negative_infinity"]), (2, 1, 1))
            self.assertEqual(bins(row), {"0": 2, "-2": 1, "1.25": 1, "NaN": 2, "-Infinity": 1, "+Infinity": 1})
            if row["kind"] == "target":
                self.assertTrue(row["reached"])
                self.assertEqual(row["best"], "-Infinity" if row["direction"] == "min" else "+Infinity")
                self.assertEqual(row["witness"], "main.q::test:special")

    def test_unordered_samples_never_satisfy_targets(self):
        self.source("""test "unordered" {
    target (0.0/0.0) until -10.0
    target min(-(0.0/0.0)) until 10.0
}
""")
        self.command("fmt")
        for row in self.rows():
            self.assertIs(row["reached"], False)
            self.assertIsNone(row["best"])
            self.assertIsNone(row["witness"])
            self.assertIsNone(row["minimum"])
            self.assertIsNone(row["maximum"])
            self.assertEqual(row["nan_count"], 1)

    def test_f32_preserves_native_precision(self):
        self.source("""watch(float n) { sim.track(n); target n until 0.125 }
test "single" { watch(-2.25); watch(0.125); watch(2.75) }
""")
        for row in self.rows():
            self.assertEqual(row["samples"], ["-2.25", "0.125", "2.75"])
            self.assertEqual((row["minimum"], row["maximum"]), ("-2.25", "2.75"))

    def test_sparse_tags_declare_zeroes_without_retaining_payloads(self):
        for kind, tags in [("int8", [-128, 127, -1]), ("uint64", [(1 << 64) - 1, 1, 0])]:
            with self.subTest(kind=kind):
                self.source(f"""{kind} union Mode {{ Off() = {tags[0]}; On(str x) = {tags[1]}; Idle() = {tags[2]} }}
watch(Mode m) {{ sim.track(m); sim.track((m, true)) }}
test "private data" {{ watch(On("never retain me")); watch(On("nor this")); watch(Off()) }}
""")
                report = self.report()
                self.assertNotIn("never retain me", json.dumps(report))
                single, pair = report["measurements"]
                self.assertEqual(single["dimension"], "tag")
                self.assertEqual(bins(single), {"Off": 1, "On": 2, "Idle": 0})
                self.assertEqual(bins(pair), {"(Off, true)": 1, "(On, true)": 2})

    def test_nested_packed_tags_only_use_the_outer_discriminant(self):
        self.source("""union Leaf { Left(); Middle(int n); Right() }
union Outer { Number(int n); Nested(Leaf x) }
watch(Outer p) { sim.track(p); target 1 by p }
test "nested" {
    watch(Nested(Middle(1729)))
    watch(Nested(Left()))
    watch(Nested(Right()))
    watch(Number(7))
}
""")
        rows = self.rows()
        self.assertEqual(bins(rows[0]), {"Number": 1, "Nested": 3})
        self.assertEqual({r["by_key"]: r["hits"] for r in rows[1:]}, {None: 4, "Number": 1, "Nested": 3})
        self.assertNotIn("1729", "".join(r["by_key"] or "" for r in rows))

    def test_unvisited_boolean_and_enum_sites_include_every_alternative(self):
        self.source("""union State { Busy(); Idle() }
test "quiet" {
    for i in 1..0 {
        sim.track(i == 0)
        sim.track(Busy())
        target i until 2
    }
}
""")
        boolean, tags, target = self.rows()
        self.assertEqual(bins(boolean), {"true": 0, "false": 0})
        self.assertEqual(bins(tags), {"Busy": 0, "Idle": 0})
        self.assertIs(target["reached"], False)
        for row in (boolean, tags, target):
            self.assertEqual(row["hits"], 0)
            self.assertEqual(row["observation"], "unexplored")
            self.assertIsNone(row["witness"])

    def test_collection_and_nested_tuple_data_only_exposes_lengths(self):
        self.source("""test "collection" {
    xs = [77, 78, 79]
    nest = [[85], [80, 90]]
    text = "sensitive"
    w = utf16("😀")
    d = {"private key": 1, "redacted": 8}
    sim.track(xs)
    sim.track(text)
    sim.track(nest)
    sim.track(w)
    sim.track(d)
    sim.track((nest, (text, w)))
    target xs.len() until 3
}
""")
        report = self.report()
        rows = report["measurements"]
        self.assertEqual([r["samples"] for r in rows[:5]], [["3"], ["9"], ["2"], ["2"], ["2"]])
        self.assertTrue(all(r["dimension"] == "length" for r in rows[:5]))
        self.assertEqual(bins(rows[5]), {"(2, (9, 2))": 1})
        self.assertEqual(rows[6]["best"], "3")
        for payload in ("sensitive", "private key", "redacted"):
            self.assertNotIn(payload, json.dumps(report))

    def test_integrity_label_does_not_publish_input_payloads(self):
        self.source("""test "input" {
    match read_line(stdin, max=80) {
        ok(line) => { sim.track(line); target line.len() }
        err(TooLong _) => assert false
        none => assert true
    }
}
""")
        report = self.report(stdin=b"opaque data\n")
        self.assertEqual(bins(report["measurements"][0]), {"11": 1})
        self.assertNotIn("opaque data", json.dumps(report))
        self.assertEqual(self.rows(stdin=b"")[0]["hits"], 0)

    def test_inaccessible_variant_names_cannot_be_observed(self):
        (self.work / "library.q").write_text("""union Item { Public(); private Hidden() }
create() { return Hidden() }
""")
        for statement in ("sim.track(value)", "sim.track((value, true))", "target 0 by value"):
            self.source(f"""#from "library.q" import create
test "privacy" {{ value = create(); {statement} }}
""")
            self.assertIn(b"private variants", self.command("check", status=1).stderr)

    def test_wide_domains_have_exact_extrema_and_explicit_loss(self):
        self.source("""test "bounded" {
    for i in 0..10000 {
        target i by i until 10000
        sim.track(i)
    }
}
""")
        rows = self.rows()
        groups = [r for r in rows if r["by_key"] is not None]
        global_rows = [r for r in rows if r["by_key"] is None]
        self.assertGreater(len(groups), 0)
        self.assertLess(len(groups), 1000)
        self.assertTrue(all(r["observation"] == "partial" for r in groups))
        self.assertTrue(all(r["reached"] is None for r in groups))
        for row in global_rows:
            self.assertEqual(row["observation"], "partial")
            self.assertGreater(row["lost_samples"], 0)
            self.assertEqual(row["hits"], 10001)
            self.assertEqual(row["finite"], 10001)
            self.assertEqual(row["minimum"], "0")
            self.assertEqual(row["maximum"], "10000")
        target, = [r for r in global_rows if r["kind"] == "target"]
        self.assertEqual(target["missing_groups"] + len(groups), 10001)
        self.assertEqual(target["best"], "10000")
        self.assertTrue(target["reached"])
        query = "select minimum, maximum, hits, lost_samples from measurements where by_key is null order by line"
        recovered = self.query(query)
        self.assertEqual([r["lost_samples"] for r in recovered], [r["lost_samples"] for r in global_rows])

    def test_runtime_data_disappears_from_ordinary_artifacts(self):
        program = """positive(int x) { return x > 0 }
observe(int n) {
    sim.track(positive(n))
    target n by n > 0
    return n
}
test "event" { assert observe(-5) == -5; assert observe(2) == 2 }
print(observe(1))
"""
        self.source(program)
        checked = self.command("check")
        self.assertNotIn(b"unused function", checked.stderr)
        self.assertEqual(self.command("test").stdout, b"PASS event\n")
        self.assertEqual(self.command("run").stdout, b"1\n")
        listing = self.command("build", "--asm").stdout
        self.assertNotIn(b"rt_cover", listing)
        self.assertNotRegex(listing, rb"(?m)^(sample_|flush_display:)")
        measured = (self.work / "main").read_bytes()
        evidence = self.rows()
        self.assertEqual(bins(evidence[0]), {"false": 1, "true": 1})
        sql = "select function, name from refs where kind='projection'"
        self.assertEqual(self.query(sql), [{"function": "observe", "name": "positive"}])
        self.source(program.replace("sim.track(positive(n))", "").replace("target n by n > 0", ""))
        self.command("build")
        self.assertEqual((self.work / "main").read_bytes(), measured)

    def test_projection_calls_are_pure_total_and_terminate(self):
        body = """near(int n) { return n < 3 }
project(int x) { return near(x) }
test "projection" { for i in 0..4 { sim.track(project(i)) } }
"""
        self.source(body)
        measured = self.report()
        self.assertEqual(bins(measured["measurements"][0]), {"true": 3, "false": 2})
        edges = {r["name"]: r["hits"] for r in measured["coverage"] if r["kind"] == "instance"}
        self.assertEqual((edges["near"], edges["project"]), (5, 5))
        for prefix in ["print(n)", "while n == 2 { print(n) }", "while n == 1 { _ = n }"]:
            with self.subTest(prefix=prefix):
                self.source(body.replace("return n", prefix + "; return n", 1))
                for command in ["check", "test", "cover"]:
                    self.assertIn(b"pure, total", self.command(command, status=1).stderr)

    def test_bad_observations_fail_during_checking(self):
        invalid = [
            ("sim.track(rand())", b"pure, total"),
            ("sim.track(x + 2)", b"pure, total"),
            ("sim.track(unresolved)", b"undefined name"),
            ("sim.track(1, 2)", b"one positional argument"),
            ("sim.track()", b"one positional argument"),
            ("sim.track((1,2,3,4,5,6,7,8,9))", b"at most 8 fields"),
            ("sim.track(recorded)", b"explicit projection"),
            ("target min(0,1)", b"one positional argument"),
            ("target x by (1,2,3,4,5,6,7,8)", b"at most 8 fields"),
            ("target x by rand()", b"pure, total"),
            ('target x by "hello"', b"scalar projection"),
            ("target x until x", b"fixed numeric bound"),
            ("target true", b"numeric expression"),
            ("target 1.0 until 0.0/0.0", b"fixed numeric bound"),
        ]
        for statement, message in invalid:
            with self.subTest(statement=statement):
                self.source(f"""struct Entry {{ int value }}
event(int x) {{ recorded = Entry(x); {statement} }}
test "event" {{ event(1) }}
""")
                for command in ("check", "cover"):
                    self.assertIn(message, self.command(command, status=1).stderr)

    def test_ordinary_method_and_function_names_keep_their_meaning(self):
        self.source("""struct Device { int value; track(int x) { print(x) } }
target(int n) { print(n) }
test "ordinary" { sim = Device(4); sim.track(40); target(3) }
""")
        self.command("fmt")
        self.assertEqual(self.command("test").stdout, b"40\n3\nPASS ordinary\n")
        self.assertNotIn("measurements", self.report())

    def test_unrolling_and_interleaving_preserve_exact_visits(self):
        for loop in ["unroll(3) for i in 0..6", "interleave(2) for i in [0,1,2,3,4,5,6]"]:
            with self.subTest(loop=loop):
                self.source('test "expanded" { ' + loop + ' { sim.track(i); target i until 8 } }\n')
                track, target = self.rows()
                self.assertEqual(bins(track), {str(j): 1 for j in range(7)})
                self.assertEqual(bins(target), bins(track))
                self.assertEqual(target["best"], "6")
                self.assertFalse(target["reached"])

    def test_threaded_workers_cannot_drop_shared_counts(self):
        workers = 6
        start = "".join(f"    w{j} = thread.start(worker, {j})\n" for j in range(workers))
        join = "".join(f"    n{j} = join(w{j})\n    assert n{j} == {j}\n" for j in reversed(range(workers)))
        self.source("""worker(int value) {
    for i in 0..4000 {
        sim.track(i < 3000)
        target value by i < 3000
    }
    return value
}
test "concurrency" {
""" + start + join + "}\n")
        for _ in range(2):
            rows = self.rows()
            self.assertEqual(bins(rows[0]), {"true": workers * 3000, "false": workers * 1001})
            for row in rows[1:]:
                count = {None: 4001, "true": 3000, "false": 1001}[row["by_key"]]
                self.assertEqual(bins(row), {str(j): count for j in range(workers)})
                self.assertEqual(row["best"], str(workers - 1))

    def test_skipped_cpu_variants_do_not_contribute_zero_hits(self):
        self.source("""test "counter" (dispatch = all_variants) {
    sim.track(true)
    target 42 until 41
}
""")
        data = self.report()
        self.assertEqual(len(data["measurements"]), 8)
        absent = [r for r in data["measurements"] if r["hits"] is None]
        self.assertEqual(len(absent), 2 * data["skipped"])
        for row in absent:
            self.assertEqual(row["observation"], "unavailable")
            self.assertIsNone(row["reached"])
            self.assertEqual(row["samples"], [])
        self.assertEqual(len(self.rows("--target=v1")), 2)

    def test_evidence_joins_typed_instances_and_expires_with_the_source(self):
        self.source(SERIES)
        sql = """select i.function as name, m.kind, m.hits, m.observation, m.samples, m.frequencies
                 from measurements m join instances i on i.key = m.instance
                 where m.line = 3"""
        missing = [{"name": "observe", "kind": "track", "hits": None, "observation": "unavailable",
                    "samples": [], "frequencies": []}]
        measured = [{"name": "observe", "kind": "track", "hits": 9, "observation": "exercised",
                     "samples": ["false", "true"], "frequencies": [6, 3]}]
        self.assertEqual(self.query(sql), missing)
        self.report("--no-cache")
        self.assertEqual(self.query(sql), missing)
        self.report()
        for flags in [(), (), ("--no-update",)]:
            self.assertEqual(self.query(sql, *flags), measured)
        self.assertEqual(self.query(sql, "--no-cache"), missing)
        self.assertEqual(self.query(sql, "--cpu=zen5"), missing)
        self.source("\n" + SERIES)
        self.assertEqual(self.query(sql, "--no-update"), measured)
        changed = self.query("select distinct observation from measurements")
        self.assertEqual(changed, [{"observation": "stale"}])
        self.source(SERIES)
        self.assertEqual(self.query(sql), measured)
        self.command("cache", "clean")
        self.assertEqual(self.query(sql), missing)

    def test_numeric_high_cardinality_does_not_displace_finite_alternatives(self):
        self.source("""union Mode { Empty(); Ready(int x); Gone() }
test "finite" {
    for i in 0..7000 {
        sim.track(i)
        state = Ready(i) if i < 6000 else Gone()
        sim.track(state)
        sim.track(i < 6000)
    }
}
""")
        numbers, states, booleans = self.rows()
        self.assertGreater(numbers["lost_samples"], 0)
        self.assertEqual(states["lost_samples"], 0)
        self.assertEqual(booleans["lost_samples"], 0)
        self.assertEqual(bins(states), {"Ready": 6000, "Gone": 1001, "Empty": 0})
        self.assertEqual(bins(booleans), {"true": 6000, "false": 1001})

    def test_fixed_array_specializations_retain_their_shape(self):
        self.source("""generic N
watch(int xs[N]) { sim.track(xs) }
test "fixed" { int x[3]; int y[4]; watch(x); watch(y) }
""")
        rows = self.rows()
        self.assertEqual(len({r["identity"] for r in rows}), 2)
        self.assertEqual({r["type"]: bins(r) for r in rows}, {"int[3]": {"3": 1}, "int[4]": {"4": 1}})
        sql = "select distinct type, maximum from measurements order by type"
        self.assertEqual(self.query(sql), [{"type": "int[3]", "maximum": "3"}, {"type": "int[4]", "maximum": "4"}])

    def test_parallel_kernel_observations_use_the_worker_instance(self):
        self.source("""test "parallel" {
    int a[10007]
    par for det(grain=17) i in 0..10006 {
        a[i] = i
        sim.track(i > 1024)
        target i
    }
}
""")
        track, target = self.rows()
        self.assertEqual(track["name"], "parallel.par1")
        self.assertEqual(bins(track), {"true": 8982, "false": 1025})
        self.assertEqual(target["best"], "10006")
        self.assertEqual(target["witness"], "main.q::test:parallel")
        self.assertEqual(self.query("select distinct hits from measurements"), [{"hits": 10007}])
