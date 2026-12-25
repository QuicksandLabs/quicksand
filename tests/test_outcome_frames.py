from support import QS
from test_outcome_text import OutcomeCase
import re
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
        source = self.transaction.replace("CLEANUP", "id") + """struct Inner { str text }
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
"""
        self.source(source)
        self.outputs({1: "finish 1\nok 1\n", 7: "undo in7\n7 x7\n"})
        self.command("build", "--require-algebraic-result")


        self.source(source.replace('probe(int n) {', 'probe(int n) {\n    if n == 5 { err("fallback") }'))
        self.outputs({5: "undo fallback\n5 x5\n", 7: "undo in7\n7 x7\n"})
        self.identical_builds()
        self.source(source.split("n = read_int(stdin)")[0] + """test "cleanup" {
    match use(1) { ok(v) => assert v==1 err(_) => assert false }
    match use(7) { ok(_) => assert false err(Bad b) => assert b.why=="x7" err(_) => assert false }
}
""")
        expected=b"finish 1\nundo in7\nPASS cleanup\n"
        self.assertIn(expected, self.command("test").stdout)
        self.assertIn(expected, self.command("cover").stdout)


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
                self.assertEqual(result.stderr, b"panic at line 9: DivisionByZero\nsecondary err at line 13: Bad {code=5, why=x5}\n")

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
        self.assertEqual(result.stderr, b"panic at line 5: DivisionByZero\nsecondary err at line 9: Other {code=5}\n")

    def test_failure_destroyer_can_raise_a_typed_panic(self):
        self.source("""struct Bad { int code }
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
""")
        self.outputs({1: "1\n"})
        self.uncaught(7, "panic at line 6: Bad {code=7}\nsecondary err at line 10: Bad {code=7}\n")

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
        self.source(source.replace("FIELD", "str why").replace("VALUE", '"literal"'))
        self.outputs({1: "1\n", 7: "Bad(why=literal)\n"})
        dynamic = source.replace("FIELD", "str why").replace("VALUE", '"x" + str(n)')
        dynamic = dynamic.replace("err(Bad) check", "err(Bad | OutOfMemory) check")
        dynamic = dynamic.replace("print(b) }", "print(b) err(e) => print(e) }")
        self.reject(dynamic, "exceeds heap(0, static)")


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

    REGISTERS = "arg0 arg4 arg5 temp0 temp1 rbp saved0 saved1 saved2 saved3 saved4".split()

    def pinned_functions(self, prefix, body, sets):
        """One function per set of registers. Each holds a variable in every register of its set."""
        functions = []
        for name, used in enumerate(sets):
            pins = "".join(f"    {self.REGISTERS[j]} long p{k} = (long) n * {j + 3} + {k}\n" for k, j in enumerate(used))
            seen = ", ".join(f"p{k}" for k in range(len(used)))
            total = " + ".join(f"p{k}" for k in range(len(used)))
            functions.append(f"noinline {prefix}{name}(int n) {{\n{pins}" +
                             body.replace("SEEN", seen).replace("TOTAL", f"({total})") + "}\n")
        return "".join(functions)

    def same_without_pins(self, code, expected):
        """Pins choose registers, never results."""
        plain = re.sub(rf"^    (?:{'|'.join(self.REGISTERS)}) long", "    long", code, flags=re.M)
        self.assertNotEqual(plain, code)
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.source(plain)
                output = self.command("run", "--target=" + target).stdout
                for line in expected: self.assertIn(line.encode(), output)
                self.source(code)
                self.assertEqual(self.command("run", "--target=" + target).stdout, output)

    def test_pinned_registers_survive_every_typed_failure(self):
        functions = self.pinned_functions("work", """    for k in 1..4 {
        p0 += k
        match small(n + k) {
            ok(v) => p0 += v
            err(Small e) => print("small", e.code, SEEN)
        }
        match wide(n + k) {
            ok(v) => p0 += v
            err(Wide e) => print("wide", e.a, e.b, e.c, SEEN)
            err(_) => print("text", SEEN)
        }
        match named(n + k) {
            ok(v) => print(v, SEEN)
            err(Bad e) => print("named", e.code, e.why, SEEN)
            panic(p) => print(p, SEEN)
        }
        match guarded(n + k) {
            ok(v) => print("guarded", v, SEEN)
            err(Bad e) => print("guarded", e.why, SEEN)
            err(_) => print("guarded other", SEEN)
            panic(p) => print("guarded", p, SEEN)
        }
        match guarded(n + k) {
            ok(v) => print("again", v, SEEN)
            err(_) => print("again failed", SEEN)
            panic(_) => print("again panicked", SEEN)
        }
    }
    t = Tx(n + 20, "outer")
    if n % 3 == 1 { err(Wide(p0, TOTAL, n)) }
    v = named(n)
    commit(t)
    return v + str(TOTAL)
""", [range(11), [0], [1, 2], [3, 4], [5], [6], [7], [8], [9, 10]])
        calls = "".join(f"""    match work{j}(n) {{
        ok(v) => print("work", v)
        err(Wide e) => print("work", e.a, e.b, e.c)
        err(Bad e) => print("work", e.code, e.why)
        err(e) => print("work", e)
        panic(p) => print("work", p)
    }}
""" for j in range(9))
        self.same_without_pins(self.transaction.replace("CLEANUP", "100 / (id - 5)") + """struct Small { int code }
struct Wide { long a; long b; long c }
struct Halt { int at }
noinline small(int n) {
    if n % 3 == 0 { err(Small(n)) }
    return n + 1
}
noinline wide(int n) {
    if n % 3 == 1 { err(Wide(n, n + 1, n + 2)) }
    if n % 5 == 3 { err("plain") }
    return n
}
noinline named(int n) {
    if n % 4 == 1 { err(Bad(n, "x" + str(n))) }
    if n % 4 == 2 { panic(Halt(n)) }
    return "v" + str(n)
}
inline guarded(int n) {
    t = Tx(n, "t")
    if n % 2 == 1 { err(Bad(n, "g" + str(n))) }
    v = small(n)
    commit(t)
    return v
}
""" + functions + "for n in 0..5 {\n" + calls + "}\n",
                               ["guarded DivisionByZero ", "guarded other ", "again panicked ", "small 3 ", "wide 4 5 6 ",
                                "text ", "named 5 x5 ", "Halt(at=2) ", "work Halt(at=2)", "work v3"])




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

    def test_pinned_registers_survive_workers_and_tail_calls(self):
        functions = self.pinned_functions("tasks", """    for workers in 1..2 {
        apply (sched = Scheduler(threads = workers)) {
            for k in 1..3 {
                p0 += k
                a = spawn work(n + k)
                b = spawn work(n + k + 1)
                match await a {
                    ok(v) => print("task", v, SEEN)
                    err(Bad e) => print("task", e.why, SEEN)
                    err(_) => print("task failed", SEEN)
                    panic(p) => print("task", p, SEEN)
                }
                match await b {
                    ok(v) => print("task", v, SEEN)
                    err(_) => print("task failed", SEEN)
                    panic(_) => print("task panicked", SEEN)
                }
            }
        }
        match block(n + workers, workers) {
            ok(v) => print("block", v, SEEN)
            err(Bad e) => print("block", e.why, SEEN)
            err(_) => print("block failed", SEEN)
            panic(p) => print("block", p, SEEN)
        }
    }
    h = thread.start(work, n)
    match thread.join(h) {
        ok(v) => print("thread", v, SEEN)
        err(Bad e) => print("thread", e.why, SEEN)
        err(e) => print("thread", e, SEEN)
    }
    become last(n, TOTAL)
""", [range(11), [0, 6, 7, 8], [1, 2, 3, 4, 5, 9, 10]])
        calls = "".join(f"""    match tasks{j}(n) {{
        ok(v) => print("last", v)
        err(Bad e) => print("last", e.why)
        err(e) => print("last", e)
        panic(p) => print("last", p)
    }}
""" for j in range(3))
        self.same_without_pins("""#from <sched> import Scheduler
#import <thread>
struct Bad { int code; str why }
struct Halt { int at }
noinline work(int n) {
    if n % 3 == 1 { err(Bad(n, "x" + str(n))) }
    if n % 4 == 3 { panic(Halt(n)) }
    return "v" + str(n)
}
noinline last(int n, long sum) {
    if n % 2 == 1 { err(Bad(n, "tail " + str(sum))) }
    if n % 5 == 4 { panic(Halt(n)) }
    return sum
}
inline block(int n, int workers) {
    apply (sched = Scheduler(threads = workers)) {
        spawn work(n)
        t = spawn work(n + 1)
        return await t
    }
}
""" + functions + "for n in 0..4 {\n" + calls + "}\n",
                               ["task v2 ", "task x4 ", "task Halt(at=3) ", "task failed ", "task panicked ", "block x1 ",
                                "block Halt(at=3) ", "thread x1 ", "thread Panicked ", "last tail ", "last Halt(at=4)"])


    def test_processor_specific_entry_reports_typed_failures(self):
        source = """struct Bad { int code; long at }
struct Named { int code; str why }
struct Halt { int at }
noinline work(int n) {
    if n == 1 { err(Bad(n, n * 2)) }
    if n == 2 { err(Named(n, "named " + str(n))) }
    if n == 3 { panic(Halt(n)) }
    if n == 4 { err("text") }
    return n
}
main() target(LEVELS) {
    n = read_int(stdin)
    match work(n) { ok(v) => print("ok", v) err(Named e) => print(e.why) err(_) => print("err") panic(p) => print(p) }
    print("done", work(n))
}
"""
        expected = [("ok 0\ndone 0\n", ""), ("err\n", "err at line 5: Bad {code=1, at=2}\n"),
                    ("named 2\n", "err at line 6: Named {code=2, why=named 2}\n"),
                    ("Halt(at=3)\n", "panic at line 7: Halt {at=3}\n"), ("err\n", "err at line 8: text\n")]
        # Every processor that runs the suite has v1, so one of these picks its default and one the variant.
        for levels in ("v4, v3, default", "v4, default", "v2, default"):
            self.source(source.replace("LEVELS", levels))
            for n, (output, error) in enumerate(expected):
                with self.subTest(levels=levels, n=n):
                    result = self.command("run", stdin=f"{n}\n".encode(), status=int(n > 0))
                    self.assertEqual((result.stdout.decode(), result.stderr.decode()), (output, error))
            self.identical_builds()

    def test_processor_specific_export_handles_typed_failures(self):
        source = """struct Bad { int code }
noinline _inner(int n) {
    if n > 3 { err(Bad(n)) }
    return n
}
int caught(int n) target(LEVELS) {
    match _inner(n) { ok(v) => return v err(Bad b) => return 1000 + b.code % 1000 }
}
"""
        (self.work / "host.c").write_text("""#include "libtyped.h"
#include <stdio.h>
int main(void) { for (int n = 3; n < 6; ++n) printf("%d\\n", caught(n)); }
""")
        for levels in ("v4, v3, default", "v2, default"):
            with self.subTest(levels=levels):
                self.source(source.replace("LEVELS", levels))
                self.command("build", "--lib", "shared", "main.q", "-o", "libtyped.so")
                subprocess.run(["cc", "-std=c17", "-I.", "host.c", "./libtyped.so", "-o", "host"], cwd=self.work, check=True)
                self.assertEqual(subprocess.run(["./host"], cwd=self.work, stdout=subprocess.PIPE, check=True).stdout,
                                 b"3\n1004\n1005\n")
        # The scalar typed C entry now shares the selected variants'
        # native outcome row, including builtin tag positions.
        self.source("""struct Bad { int code }
struct Wide { long a; long b; long c }
int err(OutOfMemory | Bad | Wide) panic(OutOfBounds) raised(int n) target(v4, v3, v2, default) {
    if n == 4 { err(OutOfMemory()) }
    if n == 5 { err(Bad(n)) }
    if n == 6 { err(Wide(n, n + 1, n - 1)) }
    if n == 7 { panic(OutOfBounds()) }
    return n
}
""")
        (self.work / "host.c").write_text("""#include "libtyped.h"
#include <stdio.h>
int main(void) {
    for (int n=3; n<=7; ++n) {
        raised_result r=raised(n);
        switch (r.tag) {
        case RAISED_OK: printf("ok %d\\n", r.value.ok); break;
        case RAISED_ERR_OUT_OF_MEMORY: printf("memory %u\\n", r.value.out_of_memory.line); break;
        case RAISED_ERR_BAD: printf("bad %d\\n", r.value.bad.code); break;
        case RAISED_ERR_WIDE: printf("wide %ld %ld %ld\\n", (long)r.value.wide.a, (long)r.value.wide.b, (long)r.value.wide.c); break;
        case RAISED_PANIC_OUT_OF_BOUNDS: printf("bounds %u\\n", r.value.out_of_bounds.line); break;
        default: return 2;
        }
    }
}
""")
        for arguments in ((), ("--target=x86-64-v1",), ("--target=x86-64-v3",)):
            with self.subTest(arguments=arguments):
                self.command("build", "--lib", "shared", *arguments, "main.q", "-o", "libtyped.so")
                subprocess.run(["cc","-std=c17","-Wall","-Wextra","-Werror","-I.","host.c","./libtyped.so","-o","host"],
                               cwd=self.work, check=True)
                self.assertEqual(subprocess.run(["./host"], cwd=self.work, stdout=subprocess.PIPE, check=True).stdout,
                                 b"ok 3\nmemory 4\nbad 5\nwide 6 7 5\nbounds 7\n")
