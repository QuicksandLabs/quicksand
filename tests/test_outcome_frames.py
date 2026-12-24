from support import QS
from test_outcome_text import OutcomeCase
import subprocess


class OutcomeFrames(OutcomeCase):
    transaction = """struct Bad { int code; str why }
linear(commit, fail=rollback) struct Tx { int id; str name }
commit(Tx t) {
    id, name = destruct t
    print("commit", id, name)
}
rollback(Tx t) {
    id, name = destruct t
    match print("rollback", CLEANUP, name) { err(_) => {} }
}
"""

    def test_cleanup_runs_before_the_failure_leaves(self):
        self.source(self.transaction.replace("CLEANUP", "id") + """check(int n) {
    if n > 5 { err(Bad(n, "x" + str(n))) }
    return n
}
use(int n) {
    first = Tx(n, "a" + str(n))
    second = Tx(n + 1, "b")
    if n == 4 { err(Bad(n, "direct")) }
    v = check(n)
    commit(first)
    commit(second)
    return v
}
n = read_int(stdin)
match use(n) {
    ok(v) => print("ok", v)
    err(Bad b) => print(b.code, b.why)
    err(e) => print(e)
    panic(p) => print(p)
}
""")
        self.outputs({1: "commit 1 a1\ncommit 2 b\nok 1\n",
                      4: "rollback 5 b\nrollback 4 a4\n4 direct\n",
                      7: "rollback 8 b\nrollback 7 a7\n7 x7\n"})
        self.identical_builds()

    def test_ended_values_are_not_cleaned_up_again(self):
        self.source(self.transaction.replace("CLEANUP", "id") + """use(int n) {
    t = Tx(n, "t" + str(n))
    if n > 5 {
        commit(t)
        err(Bad(n, "late"))
    }
    if n > 3 { err(Bad(n, "early")) }
    commit(t)
    return n
}
n = read_int(stdin)
match use(n) { ok(v) => print("ok", v) err(Bad b) => print(b.code, b.why) err(e) => print(e) }
""")
        self.outputs({1: "commit 1 t1\nok 1\n", 4: "rollback 4 t4\n4 early\n", 7: "commit 7 t7\n7 late\n"})

    def test_failure_used_inside_a_destroyer(self):
        self.source(self.transaction.replace("CLEANUP", "id") + """struct Inner { str text }
struct Probe { int id }
probe(int n) {
    if n > 3 { err(Inner("in" + str(n))) }
    return n
}
linear(finish, fail=undo) struct Step { int id }
finish(Step s) { id = destruct s; print("finish", id) }
undo(Step s) {
    id = destruct s
    match print("undo", match probe(id) { ok(v) => str(v) err(Inner i) => i.text err(e) => e }) { err(_) => {} }
}
use(int n) {
    s = Step(n)
    if n > 3 { err(Bad(n, "x" + str(n))) }
    finish(s)
    return n
}
n = read_int(stdin)
match use(n) { ok(v) => print("ok", v) err(Bad b) => print(b.code, b.why) err(e) => print(e) }
""")
        self.outputs({1: "finish 1\nok 1\n", 7: "undo in7\n7 x7\n"})

    def test_panicking_cleanup_replaces_an_error(self):
        body = self.transaction.replace("CLEANUP", "100 / (id - 5)")
        self.source(body + """use(int n) {
    t = Tx(n, "t" + str(n))
    if n > 3 { err(Bad(n, "x" + str(n))) }
    commit(t)
    return n
}
n = read_int(stdin)
match use(n) {
    ok(v) => print("ok", v)
    err(Bad b) => print(b.code, b.why)
    err(e) => print(e)
    panic(p) => print("panic", p)
}
use(n)
""")
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                result = self.command("run", "--target=" + target, stdin=b"7\n", status=1)
                self.assertEqual(result.stdout, b"rollback 50.0 t7\n7 x7\nrollback 50.0 t7\n")
                self.assertEqual(result.stderr, b"err at line 13: Bad {code=7, why=x7}\n")
                result = self.command("run", "--target=" + target, stdin=b"5\n", status=1)
                self.assertEqual(result.stdout, b"panic DivisionByZero\n")
                self.assertEqual(result.stderr, b"panic at line 9: DivisionByZero\nsecondary err at line 13: Bad\n")

    def test_panicking_cleanup_keeps_a_panic_and_names_scalar_errors(self):
        body = self.transaction.replace("CLEANUP", "100 / (id - 5)")
        self.source(body + """use(int n) {
    t = Tx(n, "t")
    if n > 3 { panic(Bad(n, "x" + str(n))) }
    commit(t)
    return n
}
use(read_int(stdin))
""")
        result = self.command("run", stdin=b"5\n", status=1)
        self.assertEqual(result.stderr, b"panic at line 13: Bad {code=5, why=x5}\n"
                                        b"secondary panic at line 9: DivisionByZero\n")
        self.source("""struct Small { int code }
struct Other { int code }
linear(commit, fail=rollback) struct Tx { int id }
commit(Tx t) { id = destruct t; print("commit", id) }
rollback(Tx t) { id = destruct t; match print(100 / (id - 5)) { err(_) => {} } }
use(int n) {
    t = Tx(n)
    if n == 1 { err(Small(n)) }
    if n == 5 { err(Other(n)) }
    commit(t)
    return n
}
use(read_int(stdin))
""")
        result = self.command("run", stdin=b"5\n", status=1)
        self.assertEqual(result.stderr, b"panic at line 5: DivisionByZero\nsecondary err at line 9: Other\n")

    def test_failure_destroyer_cannot_raise_a_typed_panic(self):
        self.reject("""struct Bad { int code }
linear(commit, fail=rollback) struct Tx { int id }
commit(Tx t) { id = destruct t; print(id) }
rollback(Tx t) {
    id = destruct t
    if id > 3 { panic(Bad(id)) }
}
use(int n) {
    t = Tx(n)
    if n > 3 { err(Bad(n)) }
    commit(t)
}
use(read_int(stdin))
""", "a typed panic out of a failure destroyer")

    def test_heap_stack_and_recursion_limits(self):
        self.source("""struct Bad { int code; str why }
struct Small { int code }
int err(Bad | OutOfMemory) heaped(int n) heap(4096) {
    if n > 3 { err(Bad(n, "x" + str(n))) }
    return n
}
int err(Bad) none_at_all(int n) heap(0) {
    if n > 3 { err(Bad(n, "literal")) }
    return n
}
int err(Bad | OutOfMemory) too_small(int n) heap(0) {
    if n > 3 { err(Bad(n, "x" + str(n))) }
    return n
}
int err(Small) stacked(int n) stack(65536) {
    if n > 3 { err(Small(n)) }
    return n
}
int err(Bad | OutOfMemory | TooDeep) panic(IntegerOverflow | StackOverflow) deep(int n, int d) recursion(8) {
    if n == 0 { err(Bad(d, "deep" + str(d))) }
    return deep(n - 1, d + 1)
}
n = read_int(stdin)
match heaped(n) { ok(v) => print(v) err(Bad b) => print(b.code, b.why) err(e) => print(e) }
match none_at_all(n) { ok(v) => print(v) err(Bad b) => print(b.code, b.why) }
match too_small(n) { ok(v) => print(v) err(Bad b) => print(b.code, b.why) err(e) => print(e) }
match stacked(n) { ok(v) => print(v) err(Small s) => print(s.code) }
match deep(n, 0) { ok(v) => print(v) err(Bad b) => print(b.code, b.why) err(e) => print(e) panic(p) => print(p) }
match deep(n * 3, 0) { ok(v) => print(v) err(Bad b) => print(b.code, b.why) err(e) => print(e) panic(p) => print(p) }
""")
        self.outputs({1: "1\n1\n1\n1\n1 deep1\n3 deep3\n",
                      5: "5 x5\n5 literal\nOutOfMemory\n5\n5 deep5\nTooDeep\n"})

    def test_static_heap_limit_counts_owned_payloads(self):
        source = """struct Bad { FIELD }
int err(Bad) check(int n) heap(0, static) {
    if n > 3 { err(Bad(VALUE)) }
    return n
}
n = read_int(stdin)
match check(n) { ok(v) => print(v) err(Bad b) => print(b) }
"""
        self.source(source.replace("FIELD", "int code").replace("VALUE", "n"))
        self.outputs({1: "1\n", 7: "Bad(code=7)\n"})
        self.reject(source.replace("FIELD", "str why").replace("VALUE", '"literal"'),
                    "unknown heap bound in 'check', cannot prove heap(0, static)")

    def test_blocks_report_typed_failures(self):
        self.source("""struct Bad { int code; str why }
struct Wide { int a; int b; int c; list(int) xs }
check(int n) {
    if n > 3 { err(Bad(n, "x" + str(n))) }
    return n
}
test "passes" { assert(check(2) == 2) }
test "typed" { assert(check(7) == 7) }
test "plain" { assert(check(2) == 3) }
test "panics" { if check(1) == 1 { panic(Wide(1, 2, 3, [4, 5])) } }
""")
        for arguments in ((), ("--target=x86-64-v1",)):
            with self.subTest(arguments=arguments):
                result = subprocess.run([QS, "test", *arguments, "main.q"], cwd=self.work, capture_output=True)
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, b"PASS passes\nFAIL typed\nFAIL plain\nFAIL panics\n")
                self.assertEqual(result.stderr, b"err at line 4: Bad {code=7, why=x7}\n"
                                                b"panic at line 9: AssertionFailed\n"
                                                b"panic at line 10: Wide {a=1, b=2, c=3, xs=[4, 5]}\n")

    def test_processor_dispatch_keeps_typed_failures(self):
        self.source("""struct Bad { int code; str why }
leaf(int n) target(v4, v3, v2, default) {
    if n > 5 { err(Bad(popcount(n), "leaf" + str(n))) }
    return popcount(n)
}
check(int n) {
    if n == 4 { err(Bad(leaf(n), "check")) }
    return leaf(n)
}
n = read_int(stdin)
match check(n) { ok(v) => print("ok", v) err(Bad b) => print(b.code, b.why) err(e) => print(e) }
print(check(n))
""")
        for arguments in ((), ("--target=x86-64-v1",), ("--target=x86-64-v3",)):
            with self.subTest(arguments=arguments):
                self.assertEqual(self.command("run", *arguments, stdin=b"3\n").stdout, b"ok 2\n2\n")
                result = self.command("run", *arguments, stdin=b"7\n", status=1)
                self.assertEqual((result.stdout, result.stderr),
                                 (b"3 leaf7\n", b"err at line 3: Bad {code=3, why=leaf7}\n"))
                result = self.command("run", *arguments, stdin=b"4\n", status=1)
                self.assertEqual((result.stdout, result.stderr),
                                 (b"1 check\n", b"err at line 7: Bad {code=1, why=check}\n"))

    def test_unrolled_loop_raises_with_owned_payload(self):
        self.source("""struct Bad { int at; str why; list(int) seen }
find(list(int) xs, int limit) {
    total = 0
    unroll(3) for x in xs {
        total += x
        if total > limit { err(Bad(x, "x" + str(total), [total, x])) }
    }
    return total
}
n = read_int(stdin)
xs = [1, 2, 3, 4, 5, 6, 7]
match find(xs, n) { ok(v) => print("ok", v) err(Bad b) => print(b.at, b.why, b.seen) err(e) => print(e) panic(p) => print(p) }
print(find(xs, n))
""")
        self.outputs({100: "ok 28\n28\n"})
        result = self.command("run", stdin=b"5\n", status=1)
        self.assertEqual((result.stdout, result.stderr),
                         (b"3 x6 [6, 3]\n", b"err at line 6: Bad {at=3, why=x6, seen=[6, 3]}\n"))
        self.identical_builds()

    def test_peeled_loop_catches_each_copy(self):
        self.source("""struct Bad { int at; str why }
leaf(int x, int limit) {
    if x > limit { err(Bad(x, "leaf" + str(x))) }
    return x
}
find(list(int) xs, int limit) {
    total = 0
    peel(2) unroll(2) for x in xs {
        total += match leaf(x, limit) { ok(v) => v err(Bad b) => b.why.len() * 100 + b.at err(e) => 0 }
    }
    return total
}
n = read_int(stdin)
print(find([1, 2, 3, 4, 5, 6, 7], n))
""")

        def expected(limit):
            return sum(x if x <= limit else 500 + x for x in range(1, 8))
        self.outputs({n: f"{expected(n)}\n" for n in (0, 2, 5, 100)})

    def test_unswitched_loop_raises_from_both_sides(self):
        self.source("""struct Bad { int at; str why }
find(int n, bool b) {
    total = 0
    unswitch(b) unroll(2) for i in 0..n {
        if b { total += i } else { total += i * 2 }
        if total > 9 { err(Bad(i, "t" + str(total))) }
    }
    return total
}
n = read_int(stdin)
for b in [true, false] {
    match find(n, b) { ok(v) => print("ok", v) err(Bad e) => print(e.at, e.why) err(e) => print(e) panic(p) => print(p) }
}
""")
        self.outputs({2: "ok 3\nok 6\n", 3: "ok 6\n3 t12\n", 5: "4 t10\n3 t12\n"})

    def test_inlined_calls_keep_inner_and_outer_failures(self):
        self.source("""struct Bad { int at; str why }
struct Hidden { list(int) xs }
struct Small { int code }
noinline deep(int x) {
    if x % 2 == 1 { err(Hidden([x, x + 1])) }
    return x
}
inline middle(int x) {
    v = match deep(x) { ok(v) => v err(Hidden h) => h.xs[0] + h.xs[1] }
    if v > 20 { err(Bad(v, "mid" + str(x))) }
    return v
}
inline outer(int x) {
    if x == 6 { err(Small(x)) }
    return middle(x) + 1
}
run(int n) {
    total = 0
    for i in 0..n {
        total += match outer(i) {
            ok(v) => v
            err(Bad b) => b.at * 100 + b.why.len()
            err(Small s) => s.code * 1000
            err(e) => 0
            panic(p) => 0
        }
    }
    return total
}
n = read_int(stdin)
print(run(n))
print(outer(n))
""")

        def outer(i):
            if i == 6:
                return 6000
            v = 2 * i + 1 if i % 2 else i
            return v * 100 + 3 + len(str(i)) if v > 20 else v + 1
        self.outputs({n: f"{sum(outer(i) for i in range(n + 1))}\n{outer(n)}\n" for n in (1, 3, 5, 7)})
        self.source("""struct Bad { int code; str why }
linear(commit, fail=rollback) struct Tx { int id; str name }
commit(Tx t) { id, name = destruct t; print("commit", id, name) }
rollback(Tx t) { id, name = destruct t; match print("rollback", id, name) { err(_) => {} } }
inline step(int n, str label) {
    t = Tx(n, label + str(n))
    text = "s" + str(n)
    if n > 5 { err(Bad(n, text)) }
    commit(t)
    return text.len()
}
use(int n) {
    first = Tx(n + 10, "outer")
    a = step(n, "a")
    b = step(n + 3, "b")
    commit(first)
    return a + b
}
n = read_int(stdin)
match use(n) { ok(v) => print("ok", v) err(Bad b) => print(b.code, b.why) err(e) => print(e) panic(p) => print(p) }
""")
        self.outputs({1: "commit 1 a1\ncommit 4 b4\ncommit 11 outer\nok 4\n",
                      3: "commit 3 a3\nrollback 6 b6\nrollback 13 outer\n6 s6\n",
                      7: "rollback 7 a7\nrollback 17 outer\n7 s7\n"})
        self.source("""struct Small { int code }
inline int err(Small) check(int x) {
    if x > 3 { err(Small(x)) }
    return x
}
int err(Small) pair(int a) { return check(a) }
int err(Small) twice(int a) {
    unroll(2) for i in 0..3 { _ = check(a) }
    return a
}
n = read_int(stdin)
print(match pair(n) { ok(v) => v err(Small s) => s.code * 10 })
print(match twice(n) { ok(v) => v err(Small s) => s.code * 100 })
print(match check(n) { ok(v) => v err(Small s) => s.code * 1000 })
""")
        self.outputs({1: "1\n1\n1\n", 7: "70\n700\n7000\n"})
