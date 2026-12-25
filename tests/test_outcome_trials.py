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
