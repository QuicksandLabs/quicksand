import re

from support import CompilerCase


class OutcomeTrials(CompilerCase):
    types = """struct Bad { int code; str why; list(int) xs }
struct Small { int code }
struct Other { int code }
"""

    def failing(self, *command):
        result = self.command(*command, status=1)
        return result.stdout.decode(), result.stderr.decode()

    def test_property_shrinks_to_the_boundary_of_one_type(self):
        self.source(self.types + """check(int n) {
    if n > 40 { err(Bad(n, "x" + str(n), [n, 1])) }
    return n
}
test "typed" {
    property int n
    check(n)
}
""")
        output, errors = self.failing("test")
        self.assertIn("FAIL typed", output)
        self.assertIn("    n = 41\nerr at line 5: Bad {code=41, why=x41, xs=[41, 1]}\n", errors)
        case = re.search("--replay ([0-9a-f]{64})", errors).group(1)
        output, errors = self.failing("test", "--replay", case)
        self.assertIn("(1 replayed)", output)
        self.assertIn("    n = 41\nerr at line 5: Bad {code=41, why=x41, xs=[41, 1]}\n", errors)

    def test_register_payload_keeps_its_type_while_shrinking(self):
        self.source(self.types + """int err(Small | Other) check(int n) {
    if n < -20 { err(Other(n)) }
    if n > 40 { err(Small(n)) }
    return n
}
test "low" {
    property int n where n <= 40
    _ = check(n)
}
test "high" {
    property int n where n >= -20
    _ = check(n)
}
test "handled" {
    property int n
    assert (match check(n) { ok(v) => v == n err(Small s) => s.code > 40 err(Other o) => o.code < -20 })
}
""")
        output, errors = self.failing("test")
        self.assertIn("    n = -21\nerr at line 5: Other {code=-21}\n", errors)
        self.assertIn("    n = 41\nerr at line 6: Small {code=41}\n", errors)
        self.assertIn("PASS handled (100 cases", output)

    def test_long_text_is_cut_and_marked(self):
        self.source(self.types + """struct Long { str text; utf16 wide }
test "long" {
    property int n
    if n > 10 { err(Long("a" * 5000, utf16("b"))) }
}
test "wide" {
    property int n
    if n > 10 { err(Long("ab", utf16("né"))) }
}
""")
        output, errors = self.failing("test")
        self.assertRegex(errors, r"err at line 7: Long \{text=a{4085} \(truncated\)\n")
        self.assertIn("err at line 11: Long {text=ab, wide=né}\n", errors)

    def test_cleanup_panic_reports_the_lost_error(self):
        self.source(self.types + """atomic int runs = 0
linear(commit, fail=rollback) struct Tx { int id }
commit(Tx t) { id = destruct t }
rollback(Tx t) { id = destruct t; if id > 30 { panic("rollback") } }
use(int n) {
    t = Tx(n)
    if n > 20 { err(Small(n)) }
    commit(t)
}
test "clean" {
    property int n where 0 <= n <= 100
    assert runs.fetch_add(1) == 0
    if n > 30 { use(n) }
}
""")
        output, errors = self.failing("test")
        self.assertIn("n = 31\npanic at line 7: rollback\nsecondary err at line 10: Small {code=31}\n", errors)

    def test_simulation_reports_the_type(self):
        self.source(self.types + """work(int n) { return n + 1 }
sim "typed" (runs=20, seed=5, sched=Sim(threads=2)) {
    t = spawn work(1)
    v = await t
    property int n where 0 <= n <= 9
    if n > 6 { panic(Bad(n, "sim" + str(v), [])) }
}
""")
        output, errors = self.failing("sim")
        self.assertIn("FAIL typed", output)
        self.assertIn("    n = 7\npanic at line 9: Bad {code=7, why=sim2, xs=[]}\n", errors)

    def test_same_site_different_nominal_failures_do_not_merge_when_shrinking(self):
        self.source("""struct Even { int n }
struct Odd { int n }
noinline int err(Even | Odd) check(int n) {
    if n > 40 { if n % 2 == 0 { err(Even(n)) } else { err(Odd(n)) } }
    return n
}
test "same-site" {
    property int n where n >= 0
    _ = check(n)
}
""")
        output, errors = self.failing("test")
        self.assertIn("FAIL same-site", output)
        self.assertIn("n = 41\nerr at line 4: Odd {n=41}\n", errors)
        replay = re.search(r"--replay ([0-9a-f]{64})", errors).group(1)
        self.assertIn("(1 replayed)", self.failing("test", "--replay", replay)[0])
