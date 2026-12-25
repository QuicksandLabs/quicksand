import json

from support import CompilerCase


SAMPLE = """sample(int x) {
    if x > 0 {
        return 17
    }
    return 19
}

other(int x) {
    return x * 2
}

test "positive" {
    assert sample(1) == 17
    print(42)
}
test "negative" {
    assert sample(-2) == 19
}
print("not a test", sample(3))
"""


def entries(report, kind, name=None):
    return [r for r in report["coverage"] if r["kind"] == kind and (name is None or r["name"] == name)]


def source(report, kind="line"):
    return {(r["line"], r["outcome"]): r["hits"] for r in report["source"] if r["kind"] == kind}


class Coverage(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(SAMPLE)

    def report(self, *options, stdin=b""):
        result = self.command("cover", "--format=json", *options, stdin=stdin)
        self.assertEqual(result.stdout.count(b"\n"), 1)
        data = json.loads(result.stdout)
        self.assertRegex(data["build"], r"^[0-9a-f]{64}$")
        for row in data["coverage"]:
            self.assertEqual(row["build"], data["build"])
            self.assertEqual(row["suite"], data["suite"])
            self.assertEqual(row["stability"], "unmeasured")
            self.assertEqual(bool(row["witnesses"]), bool(row["hits"]))
            self.assertEqual(row["witness"], row["witnesses"][0] if row["witnesses"] else None)
        return data

    def query(self, sql, *flags):
        return json.loads(self.command("query", "--format=json", *flags, sql).stdout)

    def test_text_report_and_test_visibility(self):
        text = self.command("cover").stdout.decode()
        self.assertTrue(text.startswith("42\nPASS positive\nPASS negative\n"))
        self.assertNotIn("not a test", text)
        self.assertIn("2 tests   0 skipped\n", text)
        self.assertIn("Source\n", text)
        self.assertIn("Instances and outcomes\n", text)
        self.assertIn("sample(int) instance 2 exercised", text)
        self.assertIn("other(int) instance 0 unexplored", text)
        self.assertFalse((self.work / "main").exists())

    def test_source_branches_and_witnesses(self):
        report = self.report()
        self.assertEqual(report["tests"], 2)
        self.assertEqual(report["lines"], {"total": 8, "exercised": 6})
        self.assertEqual(report["branches"], {"total": 6, "exercised": 4})
        self.assertEqual(source(report), {(n, ""): count for n, count in
                         [(2, 2), (3, 1), (5, 1), (9, 0), (13, 1), (14, 1), (17, 1), (19, 0)]})
        self.assertEqual(source(report, "branch")[(2, "true")], 1)
        self.assertEqual(source(report, "branch")[(2, "false")], 1)
        item = entries(report, "instance", "sample")[0]
        self.assertEqual(item["types"], ["int"])
        self.assertEqual(item["witnesses"], ["main.q::test:positive", "main.q::test:negative"])
        self.assertEqual(item["hits"], 2)
        self.assertEqual(entries(report, "instance", "main")[0]["hits"], 0)
        self.assertEqual(entries(report, "instance", "other")[0]["observation"], "unexplored")
        self.assertIsNone(entries(report, "instance", "other")[0]["witness"])
        self.assertEqual([r["outcome"] for r in entries(report, "effect", "positive")], ["io.write"])
        for row in report["coverage"]:
            self.assertEqual(row["file"], "main.q")
            self.assertRegex(row["span"], r"^main\.q@[0-9]+-[0-9]+$")
            self.assertRegex(row["identity"], r"^[0-9a-f]{64}$")

    def test_native_typed_outcome_alternatives_are_counted_separately(self):
        self.source("""struct Bad { int code }
struct Wide { int64 code; int64 extra }
noinline int? err(Bad | Wide) produce(int n) {
    if n<0 {return err(Bad(n))}
    if n==0 {return err(Wide(17,123456789))}
    if n==2 {return none}
    return n
}
noinline int? err(Wide | Bad) relay(int n) {return produce(n)}
noinline int panic(Bad) fail(int n) { if n<0 {return panic(Bad(n))}; return n }
test "typed" {
    for n in -1..3 {
        match relay(n) {
            ok(v)=>assert v==n
            err(Bad e)=>assert e.code==-1
            err(Wide e)=>assert e.code==17 && e.extra==123456789
            none=>assert n==2
        }
        match fail(n) {ok(v)=>assert v==n;panic(Bad e)=>assert e.code==-1}
    }
}
""")
        report = self.report("--no-cache")
        observed = {(r["name"], r["kind"], r["outcome"]): r["hits"]
                    for r in report["coverage"] if "Bad" in r["outcome"] or "Wide" in r["outcome"]}
        self.assertEqual(observed, {
            ("typed", "call", "err.Bad"): 1,
            ("typed", "call", "err.Wide"): 1,
            ("typed", "call", "panic.Bad"): 1,
            ("typed", "handler", "matched err.Bad"): 1,
            ("typed", "handler", "skipped err.Bad"): 2,
            ("typed", "handler", "matched err.Wide"): 1,
            ("typed", "handler", "skipped err.Wide"): 1,
            ("typed", "handler", "matched panic.Bad"): 1,
            ("typed", "handler", "skipped panic.Bad"): 0,
            ("relay", "call", "err.Bad"): 1,
            ("relay", "call", "err.Wide"): 1,
            ("produce", "check", "err.Bad"): 1,
            ("produce", "check", "err.Wide"): 1,
            ("fail", "check", "panic.Bad"): 1,
        })
        self.assertFalse(any(r["outcome"] in ("err.str", "panic.str") for r in report["coverage"]))
        self.assertEqual(report, self.report())

    def test_typed_and_legacy_custom_outcomes_have_distinct_counters(self):
        self.source("""struct Bad { int code }
noinline mixed(int n) {
    if n<0 {return err(Bad(n))}
    if n==0 {return err("legacy")}
    return n
}
test "mixed" {
    for n in -1..1 {
        match mixed(n) {err(Bad e)=>assert e.code==-1;err(_)=>assert n==0;ok(v)=>assert v==1}
    }
}
""")
        report = self.report("--no-cache")
        calls = {(r["outcome"], r["hits"]) for r in report["coverage"] if r["kind"] == "call"}
        self.assertEqual(calls, {("ok", 1), ("err.Bad", 1), ("err.str", 1)})
        checks = [(r["line"], r["outcome"], r["hits"]) for r in report["coverage"]
                  if r["kind"] == "check" and r["outcome"].startswith("err.")]
        self.assertEqual(checks, [(3, "err.Bad", 1), (4, "err.str", 1)])

    def test_cold_cached_uncached_and_job_determinism(self):
        first = self.report("-j1")
        self.assertEqual(first, self.report("-j4"))
        self.assertEqual(first, self.report("-j2", "--no-cache"))

    def test_cli_format_and_option_rejection(self):
        self.assertEqual(json.loads(self.command("cover", "--format", "json", "main.q").stdout), self.report())
        for options in [("--format",), ("--format=",), ("--format=csv",), ("--format", "json", "--format=text"),
                        ("--examples", "--examples"), ("--no-update",), ("--asm",), ("-o", "result")]:
            with self.subTest(options=options):
                self.command("cover", *options, status=1)
        self.assertFalse((self.work / "result").exists())

    def test_no_tests_and_zero_denominator(self):
        self.source("")
        empty = self.report()
        self.assertEqual(empty["tests"], 0)
        self.assertEqual(empty["lines"], {"exercised": 0, "total": 0})
        self.assertEqual(empty["branches"], {"exercised": 0, "total": 0})
        self.source("print(19)\n")
        report = self.report()
        self.assertEqual(source(report), {(1, ""): 0})
        self.assertTrue(all(row["observation"] == "unexplored" for row in report["coverage"]))

    def test_ordinary_images_and_commands_remain_clean(self):
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.assertNotIn(b"positive", image)
        self.report()
        self.command("build")
        self.assertEqual(image, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"not a test 17\n")
        self.assertEqual(self.command("test").stdout, b"42\nPASS positive\nPASS negative\n")

    def test_generic_lines_combined_instances_separate(self):
        self.source("""pick(x) {
    return x
}
test "ints" { assert pick(3) == 3; assert pick(7) == 7 }
test "texts" { assert pick("abc") == "abc" }
print(pick(3.0))
""")
        data = self.report()
        self.assertEqual(source(data)[(2, "")], 3)
        rows = entries(data, "instance", "pick")
        self.assertEqual({r["types"][0]: r["hits"] for r in rows}, {"int": 2, "str": 1, "double": 0})
        self.assertEqual(len({r["instance"] for r in rows}), 3)
        self.assertEqual(len({r["identity"] for r in rows}), 3)

    def test_checks_failures_and_recovery(self):
        self.source("""divide(int a, int b) { return floordiv(a,b) }
test "division" {
    match divide(4,0) {
        ok(x) => print(x)
        panic(e) => print(e)
    }
    match divide(9,2) {
        ok(x) => print(x)
        panic(e) => print(e)
    }
}
""")
        report = self.report()
        checks = entries(report, "check", "divide")
        self.assertEqual({r["outcome"]: r["hits"] for r in checks}, {"ok": 1, "panic.DivisionByZero": 1})
        calls = entries(report, "call", "division")
        self.assertEqual(sorted((r["line"], r["outcome"]) for r in calls if r["hits"]),
                         [(3, "panic.DivisionByZero"), (7, "ok")])
        self.assertEqual([source(report)[(n, "")] for n in [4, 5, 8, 9]], [0, 1, 1, 0])
        selected = entries(report, "handler", "division")
        self.assertEqual({r["outcome"] for r in selected if r["hits"]}, {"matched ok", "skipped ok", "matched panic"})

    def test_range_proofs_remove_checks(self):
        self.source("""small(int x) { return x * 2 }
test "small" { assert small(4) == 8 }
""")
        report = self.report()
        self.assertFalse(entries(report, "check", "small"))
        self.assertEqual(entries(report, "instance", "small")[0]["hits"], 1)

    def test_suites_do_not_mix_examples(self):
        self.source("""square(int x) { return x * x }
example "square it" { assert square(2) == 4 }
test "ordinary" { assert square(1) == 1 }
""")
        first = self.report()
        self.assertEqual(first["tests"], 1)
        self.assertEqual(entries(first, "instance", "square it")[0]["observation"], "unavailable")
        with_examples = self.report("--examples")
        self.assertEqual(with_examples["suite"], "test-examples")
        self.assertEqual(with_examples["tests"], 2)
        self.assertEqual(entries(with_examples, "instance", "square")[0]["hits"], 2)
        self.assertNotEqual(with_examples["build"], first["build"])
        sql = "select suite,hits from coverage where kind='instance' and name='square'"
        self.assertEqual(self.query(sql), [{"suite": "test-examples", "hits": 2}])
        self.report()
        self.assertEqual(self.query(sql), [{"suite": "test", "hits": 1}])

    def test_failed_tests_do_not_publish_cases(self):
        self.source('test "miss" { assert false }\ntest "later" { print(7) }\n')
        result = self.command("cover", "--format=json", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"FAIL miss", result.stderr)
        self.assertIn(b"PASS later", result.stderr)
        self.assertEqual(self.query("select count(hits) from coverage"), [{"count": 0}])

    def test_cache_evidence_shared_queries_freshness_and_integrity(self):
        sql = "select name,hits,observation from coverage where name='sample' and kind='instance'"
        missing = [{"name": "sample", "hits": None, "observation": "unavailable"}]
        measured = [{"name": "sample", "hits": 2, "observation": "exercised"}]
        self.assertEqual(self.query(sql), missing)
        self.report()
        self.assertEqual(self.query(sql, "--no-update"), measured)
        self.assertEqual(self.query(sql), measured)
        self.assertEqual(self.query(sql), measured)
        self.assertEqual(self.query(sql, "--no-cache"), missing)
        self.assertEqual(self.query(sql, "--target=v1"), missing)
        self.assertEqual(self.query(sql, "--cpu=zen5"), missing)
        self.assertEqual(self.query(sql, "--numa"), missing)
        self.source("\n" + SAMPLE)
        self.assertEqual(self.query(sql, "--no-update"), measured)
        self.assertEqual(self.query(sql), [{"name": "sample", "hits": None, "observation": "stale"}])
        self.source("broken( {\n")
        self.assertEqual(self.query(sql)[0]["observation"], "stale")
        self.source(SAMPLE)
        self.assertEqual(self.query(sql), measured)
        evidence = [p for p in (self.work / "cache").rglob("*.bin") if b"QSCV" in p.read_bytes()]
        self.assertEqual(len(evidence), 1)
        good = evidence[0].read_bytes()
        damaged = bytearray(good)
        damaged[-7] ^= 4
        evidence[0].write_bytes(damaged)
        self.assertEqual(self.query(sql), missing)
        evidence[0].write_bytes(good)
        self.assertEqual(self.query(sql), measured)
        self.command("cache", "clean")
        self.assertEqual(self.query(sql), missing)

    def test_no_cache_bypasses_all_coverage_storage(self):
        self.report("--no-cache")
        self.assertFalse((self.work / "cache").exists())
        self.assertFalse((self.work / "state").exists())
        self.assertEqual(self.query("select distinct observation from coverage"), [{"observation": "unavailable"}])

    def test_queries_join_current_instances_and_test_witnesses(self):
        self.report()
        sql = """select c.name, i.types, c.hits, t.name as test from coverage c
join instances i on i.key=c.instance join tests t on t.symbol=any(c.witnesses)
where c.kind='instance' and c.name='sample' order by test"""
        self.assertEqual(self.query(sql), [{"name": "sample", "types": ["int"], "hits": 2, "test": name}
                                            for name in ["negative", "positive"]])
        rows = self.query("select source(span) as snippet, observation from coverage where kind='branch' and line=2")
        self.assertEqual(rows, [{"snippet": ">", "observation": "exercised"}] * 2)

    def test_inline_transfers_unrolled_loops_and_pins(self):
        self.source("""inline helper(int x) {
    saved1 int i = x + 7
    if x < 0 { return i }
    return i * 2
}
calculate(int n) {
    saved0 int a = n
    saved2 int b = 0
    unroll(3) for k in 1..9 {
        b += helper(k * a)
    }
    return a * b
}
test "negative" { assert calculate(-1) == -18 }
test "positive" { assert calculate(1) == 216 }
""")
        report = self.report()
        self.assertEqual(entries(report, "instance", "helper")[0]["hits"], 18)
        self.assertEqual(source(report)[(10, "")], 18)
        self.assertEqual(source(report, "branch")[(3, "true")], 9)
        self.assertEqual(source(report, "branch")[(3, "false")], 9)
        self.assertEqual(source(report, "branch")[(9, "true")], 18)
        self.assertEqual(source(report, "branch")[(9, "false")], 2)
        self.assertEqual(entries(report, "call", "calculate")[0]["hits"], 18)

    def test_interleaved_loops_residuals_and_peeled_entries(self):
        for prefix in ["", "unroll(3) ", "peel(2) unroll(3) ", "interleave(4) ", "peel(2) interleave(3) "]:
            with self.subTest(prefix=prefix):
                self.source(f"""total(list(int) xs) {{
    mut acc = 0
    {prefix}for x in xs {{
        acc += x
    }}
    return acc
}}
test "sum" {{
    assert total([]) == 0
    assert total([2]) == 2
    assert total([1, 2, 3, 4, 5, 6, 7, 8]) == 36
    assert total([1, 2, 3, 4, 5, 6, 7, 8, 9]) == 45
}}
""")
                report = self.report()
                self.assertEqual(source(report)[(4, "")], 18)
                self.assertEqual(source(report, "branch")[(3, "true")], 18)
                self.assertEqual(source(report, "branch")[(3, "false")], 4)

    def test_all_cpu_variants_skips_are_not_negative_evidence(self):
        self.source("""int bits(int n) target(v3, v2, default) { return popcount(n) }
test "counter" (dispatch = all_variants) {
    assert bits(42) == 3
    assert dispatch(v3, default) { bits(31) } == 5
}
""")
        report = self.report()
        self.assertEqual(report["tests"] + report["skipped"], 4)
        instances = entries(report, "instance", "counter")
        self.assertEqual(len(instances), 4)
        self.assertEqual(sum(r["hits"] is None for r in instances), report["skipped"])
        self.assertTrue(all(r["observation"] in ("unavailable", "exercised") for r in instances))
        one = self.report("--target=v1")
        self.assertEqual(one["tests"], 1)
        self.assertEqual(one["skipped"], 0)
        self.assertNotEqual(one["build"], report["build"])

    def test_mock_and_real_provider_evidence_separated(self):
        self.source("""read_file(str path) { return "live" }
config(str path) { return read_file(path) }
test "isolated" {
    mock read_file(path) { return "fake" }
    assert config("name") == "fake"
}
print(config("name"))
""")
        report = self.report()
        rows = entries(report, "instance", "config")
        self.assertEqual(sorted(r["hits"] for r in rows), [0, 1])
        self.assertEqual(len({r["context"] for r in rows}), 2)
        self.assertEqual([r["hits"] for r in rows if not r["context"]], [0])
        self.assertEqual(self.query("select hits from coverage where name='config' and kind='instance' order by hits"),
                         [{"hits": 0}, {"hits": 1}])

    def test_threaded_workers_use_atomic_shared_counters(self):
        workers = 8
        start = "".join(f"    w{j} = thread.start(worker, {j})\n" for j in range(workers))
        join = "".join(f"    n{j} = join(w{j})\n    assert n{j} == {j + 20001}\n"
                       for j in reversed(range(workers)))
        self.source("""worker(int value) {
    mut n = value
    for i in 0..20000 {
        n += 1
    }
    return n
}
test "concurrency" {
""" + start + join + "}\n")
        for _ in range(2):
            report = self.report()
            self.assertEqual(entries(report, "instance", "worker")[0]["hits"], workers)
            self.assertEqual(source(report)[(4, "")], workers * 20001)
            self.assertEqual(source(report, "branch")[(3, "true")], workers * 20001)

    def test_source_paths_in_imports_and_stale_imports(self):
        imported = self.work / "utils.q"
        imported.write_text("twice(int x) { return x * 2 }\n")
        self.source('#import "utils.q" as utils\ntest "calls" { assert utils.twice(8) == 16 }\n')
        report = self.report("-j4")
        self.assertEqual(entries(report, "instance", "twice")[0]["file"], "utils.q")
        sql = "select hits,observation from coverage where file='utils.q' and kind='instance'"
        self.assertEqual(self.query(sql), [{"hits": 1, "observation": "exercised"}])
        imported.write_text("twice(int x) { return x + x }\n")
        self.assertEqual(self.query(sql), [{"hits": None, "observation": "stale"}])

    def test_repeated_success_clears_every_private_counter(self):
        names = [f"case-{j}" for j in range(48)]
        body = "".join(f'test "{name}" {{ print(step({j})) }}\n' for j, name in enumerate(names))
        self.source("step(int x) { return x * 2 }\n" + body)
        report = self.report()
        step = entries(report, "instance", "step")[0]
        self.assertEqual(step["hits"], len(names))
        self.assertEqual(step["witnesses"], [f"main.q::test:{name}" for name in names])
        self.assertEqual(source(report)[(1, "")], len(names))

    def test_short_circuit_preserves_side_effects_and_predicates(self):
        self.source("""yes(int x) { print(x); return x != 0 }
test "short" {
    assert yes(1) || yes(0)
    assert !(yes(0) && yes(2))
    assert yes(3) && yes(4)
}
""")
        ordinary = self.command("test")
        report = self.command("cover", "--format=json")
        self.assertEqual(ordinary.stdout, b"1\n0\n3\n4\nPASS short\n")
        self.assertEqual(ordinary.stdout, report.stderr)
        records = json.loads(report.stdout)
        self.assertEqual(entries(records, "instance", "yes")[0]["hits"], 4)

    def test_memory_growth_and_sparse_record_blocks(self):
        statements = "\n".join(f"    xs.append({j})" for j in range(400))
        self.source('test "many" {\n    list(int) xs = []\n' + statements +
                    "\n    assert xs[399] == 399\n}\n")
        report = self.report()
        self.assertGreater(len(report["coverage"]), 1000)
        counts = source(report)
        self.assertTrue(all(counts[(j + 3, "")] == 1 for j in range(400)))
        self.assertEqual(self.query("select count(*) from coverage"), [{"count": len(report["coverage"])}])

    def test_proof_only_predicates_never_claim_a_witness(self):
        self.source("""checked(int x) {
    prove assert x > 0
    return x + 1
}
test "proved" { assert checked(4) == 5 }
""")
        report = self.report()
        goals = [r for r in entries(report, "proof", "checked") if r["outcome"] == "assert"]
        self.assertEqual(len(goals), 1)
        self.assertIsNone(goals[0]["hits"])
        self.assertEqual(goals[0]["observation"], "unavailable")
        self.assertIn("discharged", goals[0]["proof"])
        self.assertNotIn((2, ""), source(report))
        sql = "select hits,witness from coverage where proof is not null and outcome='assert'"
        self.assertEqual(self.query(sql), [{"hits": None, "witness": None}])

    def test_typed_failures_are_counted_by_type(self):
        self.source("""struct Bad { int code; str why }
struct Worse { int level }
check(int n) {
    if n > 5 { err(Bad(n, "x" + str(n))) }
    if n == 4 { err(Worse(n)) }
    if n == 3 { err("three") }
    if n == 2 { panic(Worse(n)) }
    return n
}
use(int n) { return check(n) + 1 }
recover(int n) {
    return match use(n) {
        ok(v) => v
        err(Bad b) => b.code * 10
        err(Worse w) => w.level * 100
        err(e) => e.len()
        panic(Worse w) => w.level * 1000
        panic(p) => -1
    }
}
test "all" {
    assert recover(1) == 2
    assert recover(7) == 70
    assert recover(8) == 80
    assert recover(4) == 400
    assert recover(3) == 5
    assert recover(2) == 2000
}
""")
        inference = self.command("lower", "--inference-all", "--require-algebraic-result").stdout
        self.assertIn(b"recover: algebraic result int", inference)
        report = self.report()
        calls = {r["outcome"]: r["hits"] for r in entries(report, "call", "recover")}
        self.assertEqual(calls, {"ok": 1, "err.OutOfMemory": 0, "err.str": 1, "err.Bad": 2, "err.Worse": 1,
                                 "panic.Worse": 1})
        handlers = {r["outcome"]: r["hits"] for r in entries(report, "handler", "recover")}
        self.assertEqual({k: v for k, v in handlers.items() if k.startswith("matched")},
                         {"matched ok": 1, "matched err.Bad": 2, "matched err.Worse": 1, "matched err": 1,
                          "matched panic.Worse": 1, "matched panic": 0})
        raised = {(r["line"], r["outcome"]): r["hits"] for r in entries(report, "check", "check")}
        self.assertEqual({k: v for k, v in raised.items() if "Bad" in k[1] or "Worse" in k[1]},
                         {(4, "err.Bad"): 2, (5, "err.Worse"): 1, (7, "panic.Worse"): 1})

    def test_typed_failures_through_dynamic_inlined_and_unrolled_code(self):
        self.source("""struct Bad { int code; list(int) xs }
struct Worse { int level }
dyn class Shape { int err panic area(int n) { return n } }
class Square extends Shape { int err panic area(int n) { if n > 9 { err(Bad(n, [n])) }; return n * n } }
class Line extends Shape { int err panic area(int n) { if n > 5 { err(Worse(n)) }; return 0 } }
measure(dyn Shape s, int n) { return s.area(n) }
inline small(int n) { if n == 0 { err(Worse(1)) }; return n }
sum(list(int) xs) {
    t = 0
    unroll(2) for x in xs { t += small(x) }
    return t
}
swallow(int n) {
    match small(n) { ok(v) => return v err(e) => return 9 }
}
test "shapes" {
    a = Square()
    b = Line()
    assert (match measure(a, 3) { ok(v) => v err(_) => 0 panic(_) => 0 }) == 9
    assert (match measure(a, 12) { ok(v) => v err(Bad x) => x.xs[0] err(_) => 0 panic(_) => 0 }) == 12
    assert (match measure(b, 6) { ok(v) => v err(Worse x) => x.level + 100 err(_) => 0 panic(_) => 0 }) == 106
}
test "sums" {
    assert sum([1, 2, 3]) == 6
    assert (match sum([1, 2, 0, 5]) { ok(v) => v err(Worse w) => -w.level panic(_) => 0 }) == -1
    assert swallow(0) == 9
    assert swallow(4) == 4
}
""")
        report = self.report()
        calls = {r["outcome"]: r["hits"] for r in entries(report, "call", "measure")}
        self.assertEqual((calls["ok"], calls["err.Bad"], calls["err.Worse"]), (1, 1, 1))
        inner = entries(report, "check", "small")
        self.assertEqual({r["outcome"]: r["hits"] for r in inner}, {"err.Worse": 2})
        self.assertEqual(entries(report, "instance", "small")[0]["hits"], 8)
        self.assertEqual(entries(report, "result", "small")[0]["hits"], 6)

    def test_failures_a_scheduler_reports_are_counted_where_its_block_ends(self):
        for typed in (False, True):
            with self.subTest(typed=typed):
                self.source(("struct Bad { int code }\n" if typed else "\n") + """worker(int n) {
    if n > 5 { err(%s) }
    return n
}
run(int n) {
    apply (sched=Scheduler()) {
        spawn worker(n)
    }
    return n
}
test "reported" {
    assert (match run(12) { ok(v) => v err(%s) => 0 }) == 0
    assert (match run(2) { ok(v) => v err(_) => 0 }) == 2
}
""" % (("Bad(n)", "Bad _") if typed else ('"big"', "_")))
                name = "err.Bad" if typed else "err.str"
                report = self.report()
                for outcome in ("ok", name):
                    hits = sum(r["hits"] for r in entries(report, "call") if r["outcome"] == outcome)
                    self.assertEqual(hits, 1, outcome)
                block = [r["hits"] for r in entries(report, "check", "run") if r["outcome"] == name]
                self.assertEqual(block, [1])
