import subprocess

from example_runner import emulator
from support import CompilerCase


STUB = """
class Stub {
    handle {
        Ask(x), k => k(x + 1)
        Note(text), k => {
            print("note", text)
            k()
        }
    }
}
class Doubler {
    handle {
        Ask(x), k => k(x * 2)
    }
}
"""


class Handlers(CompilerCase):
    def test_principal_operation_is_instantiated_in_the_selected_outer_context(self):
        self.source("""
class Number {
    handle { Read(n), k => k(n+1) }
}
class Text {
    handle { Read(n), k => k(str(n)+"!") }
}
class Outer {
    handle { Read(n), k => k((perform Read(n))+10) }
}
noinline ask(int n) { return perform Read(n) }
apply (num=Number()) {
    print(ask(4))
    apply (outer=Outer()) { print(ask(4)) }
}
apply (text=Text()) { print(ask(7)) }
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout, b"5\n15\n7!\n")
        report = self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertEqual(report.count(b"ask: algebraic result int"), 2)
        self.assertIn(b"ask: algebraic result str", report)
        self.assertIn(b"Outer.Read: algebraic result int", report)

    def test_principal_thread_handles_preserve_worker_context(self):
        self.source("""class Number {
    handle { Read(n), k => k(n+1) }
}
class Text {
    handle { Read(n), k => k(str(n)+"!") }
}
noinline work(int n) {return perform Read(n)}
noinline fork(int n) {return thread.start(work,n)}
noinline finish(h) {return join(h)}
apply (num=Number()) { print(finish(fork(4))) }
apply (text=Text()) { print(finish(fork(7))) }
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"5\n7!\n")
        report=self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"fork: algebraic result Thread(int)",report)
        self.assertIn(b"fork: algebraic result Thread(str)",report)
        self.assertNotIn(b"inference gap:",report)
        source="""class First { handle { Read(n), k => k(n+1) } }
class Second { handle { Read(n), k => k(n+2) } }
noinline worker(int n) {return perform Read(n)}
noinline choose(bool b) {
    if b { apply (first=First()) { return thread.start(worker,4) } }
    apply (second=Second()) { return thread.start(worker,4) }
}
print(join(choose(true)))
"""
        self.source(source)
        self.assertIn(b"different worker specializations",self.command("check","--require-algebraic-result",status=1).stderr)
        self.source(source.replace("return perform Read(n)","return n*n"))
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"16\n")

    def test_linear_operation_arguments_and_continuation_results(self):
        self.source("""class Joiner {
    handle {
        Finish(t), k => k(join(t))
        Relay(t), k => k(t)
    }
}
noinline worker(int n) {return n*n}
apply (handler=Joiner()) {
    a=thread.start(worker,7)
    print(perform Finish(a))
    b=thread.start(worker,8)
    c=perform Relay(b)
    print(join(c))
}
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"49\n64\n")
        self.source("""class Joiner {
    handle {
        Halt(t), k => { print(join(t)) }
        Decide(t,b), k => {
            if b { print(join(t)); return }
            k(t)
        }
    }
}
noinline worker(int n) {return n*n}
apply (handler=Joiner()) {
    a=thread.start(worker,7)
    perform Halt(a)
}
print("after halt")
apply (handler=Joiner()) {
    b=thread.start(worker,8)
    c=perform Decide(b,false)
    print(join(c))
}
apply (handler=Joiner()) {
    d=thread.start(worker,9)
    e=perform Decide(d,true)
    print(join(e))
}
print("end")
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"49\nafter halt\n64\n81\nend\n")
        self.source("""linear(close, fail=cancel) struct Ticket { int id }
close(Ticket t) { return destruct t }
cancel(Ticket t) { _ = destruct t }
class H {
    handle {
        Use(t), k => k(close(t))
        Relay(t), k => k(t)
    }
}
apply (handler=H()) {
    a=Ticket(7)
    print(perform Use(a))
    b=perform Relay(Ticket(8))
    print(close(b))
}
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"7\n8\n")
        self.source("""class Bad { handle { Leak(t), k => k(0) } }
noinline worker(int n) {return n}
apply (handler=Bad()) {
    a=thread.start(worker,1)
    print(perform Leak(a))
}
""")
        self.assertIn(b"linear value 't' is not ended",self.command("check","--require-algebraic-result",status=1).stderr)

    def test_immediate_arms_resume_with_a_value_or_nothing(self):
        self.output(STUB + """
work(int n) {
    perform Note("working")
    return perform Ask(n) + 100
}
apply (stub = Stub()) { print(work(4)) }
""", "note working\n105\n")

    def test_nearest_handler_that_accepts_the_operation(self):
        self.output(STUB + """
work(int n) {
    perform Note("working")
    return perform Ask(n)
}
apply (stub = Stub()) {
    print(work(4))
    apply (twice = Doubler()) { print(work(4)) }
    print(work(4))
}
""", "note working\n5\nnote working\n8\nnote working\n5\n")
        lowered = self.command("lower").stdout
        self.assertEqual(lowered.count(b" work(int n)"), 2)
        self.assertIn(b"stub=Stub@", lowered)
        self.assertIn(b"twice=Doubler@", lowered)

    def test_arms_compile_to_direct_calls(self):
        self.source(STUB + """
noinline ask(int n) { return perform Ask(n) }
apply (stub = Stub()) { print(ask(4)) }
""")
        self.assertEqual(self.command("run").stdout, b"5\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"call", listing)
        self.assertIn(b"<Stub.Ask>", listing)

    def test_arms_instantiate_for_each_argument_type(self):
        self.output("""
class Echo {
    handle {
        Show(x), k => k(str(x) + "!")
    }
}
apply (echo = Echo()) { print(perform Show(3), perform Show("hi"), perform Show(2.5)) }
""", "3! hi! 2.5!\n")

    def test_handlers_reach_spawned_tasks_and_test_settings(self):
        self.output(STUB + """
#from <sched> import Scheduler
ask(int n) { return perform Ask(n) }
apply (stub = Stub()) {
    apply (sched = Scheduler()) {
        let a = spawn ask(1)
        let b = spawn ask(2)
        print(await a + await b)
    }
}
""", "5\n")
        self.source(STUB + """
ask(int n) { return perform Ask(n) }
test "stubbed" (stub = Stub()) { assert ask(9) == 10 }
""")
        self.command("test")

    def test_unhandled_operations_are_rejected(self):
        self.reject(STUB + "print(perform Ask(1))", "no enclosing handler accepts 'Ask'")
        self.reject(STUB + "apply (stub = Stub()) { print(perform Missing(1)) }",
                    "no enclosing handler accepts 'Missing'")
        self.reject("""
class Loop {
    handle {
        Ask(x), k => k(perform Ask(x))
    }
}
apply (loop = Loop()) { print(perform Ask(1)) }
""", "no enclosing handler accepts 'Ask'")
        self.reject(STUB + "apply (stub = Stub()) { print(perform Ask(1, 2)) }", "'Ask' takes 1 argument here")

    def test_arms_that_do_not_resume_end_their_apply_block(self):
        self.output("""
class Limit {
    int left
    handle {
        Step(x), k => {
            if (left == 0) {
                print("stopped at", x)
                return
            }
            left -= 1
            k(x * 10)
        }
    }
}
class Stop {
    handle {
        Halt(code), k => { print("halt", code) }
    }
}
apply (lim = Limit(3)) {
    for i in 1..10 {
        let v = perform Step(i)
        print(v)
    }
    print("finished")
}
print("after")
apply (lim = Limit(5)) {
    print(perform Step(1) + perform Step(2))
    print("done")
}
for code in 6..8 {
    apply (stop = Stop()) {
        print("before", code)
        if (code % 2 == 1) { perform Halt(code) }
        print("kept", code)
    }
}
print("end")
""", "10\n20\n30\nstopped at 4\nafter\n30\ndone\nbefore 6\nkept 6\nbefore 7\nhalt 7\nbefore 8\nkept 8\nend\n")
        self.output("""
class Stop {
    handle {
        Halt(code), k => { print("halt", code) }
        Check(v), k => {
            if (v > 3) { return }
            k(v * 2)
        }
    }
}
step(int i) {
    let doubled = perform Check(i)
    print("step", i, doubled)
    if (i == 2) { return }
    print("after", i)
}
quit(int code) {
    print("quitting")
    perform Halt(code)
}
apply (stop = Stop()) {
    for i in 1..9 { step(i) }
    print("unreached")
}
apply (stop = Stop()) {
    step(1)
    quit(5)
    print("unreached")
}
print("end")
""", "step 1 2\nafter 1\nstep 2 4\nstep 3 6\nafter 3\nstep 1 2\nafter 1\nquitting\nhalt 5\nend\n")
        self.reject("""
class Stop {
    handle {
        Check(v), k => {
            if (v > 3) { return }
            k(v * 2)
        }
    }
}
step(int i) { return perform Check(i) }
apply (stop = Stop()) {
    let f = (int j) { return step(j) }
    print(f(1))
}
""", "performed outside the apply block's own body")
        self.output("""
class Stop {
    handle {
        Check(v), k => {
            if (v > 3) { return }
            k(v * 2)
        }
    }
}
step(int i) {
    let d = perform Check(i)
    if (d > 4) { return d + 100 }
    return d
}
twice(int i) { return step(i) + step(i + 1) }
apply (stop = Stop()) {
    for i in 1..9 {
        let x = twice(i)
        print("got", i, x)
        if (step(i) > 2 && i < 9) { print("big", i) }
    }
    print("not reached")
}
print("end")
""", "got 1 6\ngot 2 110\nbig 2\nend\n")
        self.reject("""
class Stop {
    handle {
        Halt(code), k => { print("halt", code) }
    }
}
down(int n) {
    if (n == 0) { perform Halt(1) }
    down(n - 1)
}
apply (stop = Stop()) { down(3) }
""", "a recursive call reaching a handler arm that may not resume")

    def test_arms_that_do_not_resume_at_once_are_unsupported(self):
        for arm, message in [
            ("Ask(x), k => x", "does not end by resuming"),
            ("Ask(x), k => { k(1); k(2) }", "resumed only as the last statement of its block"),
            ("Ask(x), k => { if x > 1 { return 3 } k(x) }", "returns only by resuming its continuation"),
            ("Ask(x), k => { let j = k }", "performed outside a function run by start"),
            ("Ask(x), k => k(x, x)", "resumed with at most one value"),
        ]:
            with self.subTest(arm=arm):
                self.reject("class H {\n    handle {\n        " + arm + "\n    }\n}\n"
                            "apply (h = H()) { print(perform Ask(1)) }", message)

    def test_handler_declaration_errors(self):
        self.reject("class H {\n    handle {\n        A(), k => k(1)\n        A(), k => k(2)\n    }\n}\n",
                    "duplicate handler arm 'A'")
        self.reject("class H {\n    str base\n    handle {\n        A(), k => k(base)\n    }\n}\n"
                    "apply (h = H(\"x\")) { print(perform A()) }", "handler state other than integer and bool fields")
        self.reject(STUB + "apply (stub = Stub(1)) { print(1) }", "a handler without fields takes no arguments")
        self.reject("apply (foo = 3) { print(1) }", "unknown slot 'foo'")
        self.reject("class Plain { int x }\napply (foo = Plain(1)) { print(1) }", "unknown slot 'foo'")
        self.reject("apply (clock = 3) { print(1) }", "this implementation slot")
        self.reject(STUB + "apply (x.stub = Stub()) { print(1) }", "unknown override scope 'x'")

    def test_handlers_from_another_module(self):
        (self.work / "stubs.q").write_text(STUB + "ask(int n) { return perform Ask(n) }\n")
        self.output('#import "stubs.q" as stubs\napply (s = stubs.Stub()) { print(stubs.ask(1)) }', "2\n")
        self.output('#from "stubs.q" import Stub, ask\napply (s = Stub()) { print(ask(2)) }', "3\n")

    def test_arms_run_outside_their_own_handler(self):
        self.output("""
class Outer {
    handle {
        Ask(x), k => k(x * 10)
    }
}
class Wrapper {
    handle {
        Ask(x), k => k(perform Ask(x) + 1)
    }
}
apply (outer = Outer()) {
    apply (wrap = Wrapper()) {
        print(perform Ask(2), perform Ask(perform Ask(1)))
    }
}
""", "21 111\n")

    def test_effect_bounds_count_unhandled_operations(self):
        self.reject(STUB + "pure ask(int n) { return perform Ask(n) }\napply (stub = Stub()) { print(ask(4)) }",
                    "operation 'Ask' is not handled inside 'ask' and exceeds its declared bound")
        self.reject(STUB + "ask(int n) { return perform Ask(n) }\npure twice(int n) { return ask(n) + ask(n) }\n"
                    "apply (stub = Stub()) { print(twice(4)) }",
                    "operation 'Ask' via 'ask' is not handled inside 'twice' and exceeds its declared bound")
        self.reject(STUB + "effects(fs.read) ask(int n) { return perform Ask(n) }\napply (stub = Stub()) { print(ask(4)) }",
                    "exceeds its declared bound")
        self.output(STUB + "ask(int n) { return perform Ask(n) }\n"
                    "pure local(int n) {\n    apply (stub = Stub()) { return ask(n) }\n}\nprint(local(1))", "2\n")
        report = self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"local: algebraic result int", report)

    def test_handler_fields_keep_state_for_the_apply_block(self):
        self.output("""
class FakeClock {
    int now
    handle {
        Now(), k => k(now)
        Sleep(ms), k => {
            now += ms
            k()
        }
    }
}
class Counter {
    int calls
    bool seen
    handle {
        Tick(), k => {
            calls++
            seen = true
            k(calls)
        }
        Seen(), k => k(seen)
    }
}
wait_twice() {
    perform Sleep(5)
    perform Sleep(7)
    return perform Now()
}
apply (clock = FakeClock(100)) { print(wait_twice(), perform Now()) }
apply (clock = FakeClock(0), count = Counter(0, false)) {
    print(perform Seen(), wait_twice(), perform Tick(), perform Tick(), perform Seen())
}
""", "112 112\nfalse 12 1 2 true\n")

    def test_aborting_handler_principal_resume_and_lexical_bindings(self):
        source = """
class Stop {
    handle { Check(v), k => { if v>3 { return } k(v*2) } }
}
step(int n) {
    let base = perform Check(n)
    let result = base + 1
    print(result)
}
noinline run(int n) {
    apply (stop=Stop()) { step(n) }
    print("after")
}
run(2)
run(4)
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"5\nafter\nafter\n")
        self.reject(source.replace("let result = base + 1", "result = base + 1"),
                    "implicit declaration of 'result'")

    def test_a_caught_failure_leaves_the_scopes_it_crosses(self):
        scopes = (
            ("apply (budget = Fuel(9))", "let kept = 0"),
            ("apply (alloc = arena)", "mut list(int) xs = []\n        for j in 1..99 { xs.append(j) }\n        let kept = xs.len() - 99"),
            ("apply (alloc = pool(4096))", "let list(int) xs = [i]\n        let kept = xs[0] - i"),
            ("apply (alloc = pool(512))", "let a = new Node{i}\n        let b = new Node{i}\n        a->next = b\n        b->next = a\n"
                                          "        let kept = a->val - i"),
            ("apply (sched = Scheduler(threads = 2))", "let kept = await spawn nothing(i)"),
            ("apply (sched = Scheduler())", "let kept = nothing(i)"),
            ("thread.scope", "for j in 0..1 { thread.start(bump) }\n        let kept = 0"),
        )
        for scope, body in scopes:
            for failure, arm in (("Broken(i, \"at \" + str(i))", "err(Broken b) => print(b.why)"),
                                 ('"at " + str(i)', "err(e) => print(e)")):
                kind = "err(Broken | OutOfMemory | OverBudget)" if "Broken" in failure else "err"
                rest = "\n                err(e) => print(\"other\", e)" if "Broken" in failure else ""
                with self.subTest(scope=scope, kind=kind):
                    self.output(f"""
struct Broken {{ int at; str why }}
struct Node {{
    int val
    Node *? next
    Node *? prev
    links next <-> prev
}}
atomic int32 used = 0
bump() {{ used.fetch_add(1, relaxed) }}
noinline nothing(int n) {{ return n - n }}
noinline int {kind} check(int i) {{
    if i == 2 {{ return err({failure}) }}
    return i
}}
class Stop {{
    handle {{
        Check(v), k => {{
            if (v > 7) {{ return }}
            k(v * 2)
        }}
    }}
}}
step(int i) {{
    {scope} {{
        {body}
        let d = perform Check(i)
        print("step", i, d + kept, check(i))
    }}
}}
noinline run(int first, int last) {{
    apply (budget = Fuel(400)) {{ print("spent", check(1)) }}
    apply (stop = Stop()) {{
        for i in first..last {{
            match step(i) {{
                ok(_) => print("fine", i)
                {arm}{rest}
            }}
        }}
        print("finished")
    }}
    print("left")
}}
run(1, 3)
run(2, 2)
run(6, 9)
print(used.load() % 2)
""", "spent 1\nstep 1 2 1\nfine 1\nat 2\nstep 3 6 3\nfine 3\nfinished\nleft\n"
     "spent 1\nat 2\nfinished\nleft\nspent 1\nstep 6 12 6\nfine 6\nstep 7 14 7\nfine 7\nleft\n0\n")

    def test_a_scope_that_fails_to_close_reports_outside_itself(self):
        self.output("""class Stop {
    handle {
        Check(v), k => {
            if (v > 3) { return }
            k(v * 2)
        }
    }
}
bad() { panic("worker") }
step(int i) {
    thread.scope {
        thread.start(bad)
        apply (budget = Fuel(50)) {
            let d = perform Check(i)
            print("step", i, d)
        }
    }
}
noinline run(int first, int last) {
    apply (stop = Stop()) {
        for i in first..last {
            match step(i) {
                ok(_) => print("fine", i)
                err(e) => print("failed", i, e)
                panic(p) => print("panic", i, p)
            }
        }
        print("finished")
    }
    print("left")
}
run(3, 3)
run(4, 5)
run(3, 5)
print("end")
""", "step 3 6\nfailed 3 Panicked\nfinished\nleft\nfailed 4 Panicked\nfailed 5 Panicked\nfinished\nleft\n"
     "step 3 6\nfailed 3 Panicked\nfailed 4 Panicked\nfailed 5 Panicked\nfinished\nleft\nend\n")
        self.output("""class Stop {
    handle {
        Check(v), k => {
            if (v > 3) { return }
            k(v * 2)
        }
    }
}
bad() { panic("worker") }
int err step(int i) {
    let d = perform Check(i)
    print("step", i, d)
    return d
}
noinline run(int first, int last) {
    apply (stop = Stop()) {
        for i in first..last {
            thread.scope {
                thread.start(bad)
                match step(i) {
                    ok(_) => print("fine", i)
                    err(e) => print("inner", i, e)
                    panic(p) => print("inner panic", i, p)
                }
            }
        }
        print("finished")
    }
    print("left")
}
match run(4, 5) { ok(_) => print("ok") err(e) => print("outer", e) panic(p) => print("outer panic", p) }
print("end")
""", "outer Panicked\nend\n")

    def test_a_caught_failure_leaves_nested_budgets(self):
        self.output("""
noinline int err check(int i) {
    if i == 2 { return err("two") }
    return i
}
class Stop {
    handle {
        Check(v), k => {
            if (v > 7) { return }
            k(v * 2)
        }
    }
}
noinline spend(int n) {
    int total = 0
    for j in 1..n { total += check(3) }
    return total
}
step(int i) {
    apply (budget = Fuel(50)) {
        apply (alloc = arena) {
            apply (budget = Fuel(20)) {
                let d = perform Check(i)
                print("step", i, d, check(i))
            }
        }
        print("spent", spend(5))
    }
}
noinline run(int first, int last, int more) {
    apply (budget = Fuel(1000)) {
        apply (stop = Stop()) {
            for i in first..last { match step(i) { ok(_) => print("fine", i) err(e) => print(e) } }
        }
        print("after", spend(100))
        print("more", spend(more))
    }
}
run(1, 3, 30)
match run(2, 2, 600) { ok(_) => print("unlimited") err(e) => print(e) }
match run(7, 9, 600) { ok(_) => print("unlimited") err(e) => print(e) }
""", "step 1 2 1\nspent 15\nfine 1\ntwo\nstep 3 6 3\nspent 15\nfine 3\nafter 300\nmore 90\n"
     "two\nafter 300\nOverBudget\nstep 7 14 7\nspent 15\nfine 7\nafter 300\nOverBudget\n")

    def test_stateful_handler_limits(self):
        clock = "class Clock {\n    int now\n    handle {\n        Now(), k => k(now)\n    }\n}\n"
        self.reject(clock + "apply (a = Clock(1)) {\n    apply (b = Clock(2)) { print(perform Now()) }\n}",
                    "a stateful handler installed inside another instance of itself")
        self.reject(clock + "inner() { apply (b = Clock(2)) { return perform Now() } }\n"
                    "apply (a = Clock(1)) { print(inner()) }",
                    "a stateful handler installed inside another instance of itself")
        self.reject("#from <sched> import Scheduler\n" + clock + "now() { return perform Now() }\n"
                    "apply (a = Clock(1)) {\n    apply (sched = Scheduler()) {\n        let t = spawn now()\n"
                    "        print(await t)\n    }\n}", "a task under a stateful handler")
        self.reject("class H {\n    int now\n    handle {\n        Set(now), k => k()\n    }\n}\n",
                    "an arm parameter cannot shadow the handler field 'now'")

    def test_handler_methods_share_state_with_arms(self):
        self.output("""class Queue {
    int pending
    int served
    take() {
        pending -= 1
        served += 1
        return served
    }
    drain() {
        while pending > 0 { take() }
        return served
    }
    handle {
        Push(n), k => { pending += n; k(served) }
        Flush(), k => k(drain())
        Peek(), k => k(pending * 100 + served)
    }
}
work() {
    a = perform Push(3)
    b = perform Flush()
    c = perform Push(2)
    d = perform Peek()
    e = perform Flush()
    return [a, b, c, d, e]
}
apply (q = Queue(0, 0)) { print(work()) }
apply (q = Queue(1, 10)) { print(work()) }
""", "[0, 3, 3, 203, 5]\n[10, 14, 14, 214, 16]\n")

    def test_handler_method_limits(self):
        state = "class H {\n    int n\n    get() { return n }\n    handle { Ask(), k => k(get()) }\n}\n"
        self.reject(state + "x = H(5)\nprint(x.get())", "a method of the handler 'H' is called only from its arms")
        self.reject("class H {\n    int n\n    put(int n) { return n }\n    handle { Ask(), k => k(put(1)) }\n}\n"
                    "apply (h = H(1)) { print(perform Ask()) }", "a parameter cannot shadow the handler field 'n'")
        self.source(state + "class G {\n    int m\n    unused() { return m }\n    handle { Ask(), k => k(m) }\n}\n"
                    "apply (h = H(5)) { print(perform Ask()) }")
        self.assertIn(b"unused method 'unused'", self.command("check").stderr)

    def test_arms_that_keep_their_continuation(self):
        gate = """class Gate {
    waiting = none
    handle {
        Wait(), k => { waiting = k }
        Go(), k => {
            r = waiting
            if r != none { r() }
            r()
            k()
        }
    }
}
"""
        worker = "worker(int id) {\n    print(id)\n    perform Wait()\n    print(id + 10)\n}\n"
        source = gate + worker + "apply (g = Gate()) {\n    c = start(worker, 1)\n    c()\n    c()\n" \
                 "    perform Go()\n    perform Go()\n    print(99)\n}\n"
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"1\n11\n99\n")
        self.reject(gate + worker + "apply (g = Gate()) { perform Wait() }\n",
                    "performed outside a function run by start")
        self.source(gate + "inner() {\n    perform Wait()\n    return 5\n}\nouter() {\n    print(inner() + 1)\n    inner()\n"
                    "    print(2)\n}\napply (g = Gate()) {\n    c = start(outer)\n    c()\n    perform Go()\n    perform Go()\n}\n")
        self.assertEqual(self.command("run").stdout, b"6\n2\n")
        self.reject(gate + "inner() { perform Wait() }\nouter() { inner() }\napply (g = Gate()) { outer() }\n",
                    "performed outside a function run by start")
        self.reject(gate + "down(int n) {\n    perform Wait()\n    if n > 0 { down(n - 1) }\n}\n"
                    "outer() { down(2) }\napply (g = Gate()) {\n    c = start(outer)\n    c()\n}\n", "calls itself")
        self.reject(gate + worker + "apply (g = Gate()) { print(1) }\nc = start(worker, 1)\nc()\n",
                    "outside the apply block of its handler")
        self.source(gate + worker + "run(int id) {\n    apply (g = Gate()) {\n        c = start(worker, id)\n        c()\n"
                    "        perform Go()\n    }\n}\nrun(1)\nrun(2)\n")
        self.assertEqual(self.command("run").stdout, b"1\n11\n2\n12\n")
        self.reject(source.replace("if r != none { r() }", "r(5, 6)"), "resumed with at most one value")
        valued = source.replace("if r != none { r() }", "r(7)").replace("    perform Wait()\n", "    print(perform Wait() * 2)\n")
        self.source(valued)
        self.assertEqual(self.command("run").stdout, b"1\n14\n11\n99\n")
        self.reject("class Box { held = none }\nprint(1)\n", "needs a handle block")

    def test_kept_continuations_under_separate_applies(self):
        self.source('class Turns {\n    ready = []\n    handle {\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\nclass Real { handle { Get(), k => k(1) } }\nclass Fake { handle { Get(), k => k(99) } }\n\njob(int id) {\n    perform Pause()\n    print(id + perform Get())\n}\n\napply (src = Real()) {\n    apply (t = Turns()) {\n        a = start(job, 100)\n        a()\n        perform Run()\n    }\n}\napply (src = Fake()) {\n    apply (t = Turns()) {\n        a = start(job, 200)\n        a()\n        perform Run()\n    }\n}\n')
        self.assertEqual(self.command("run").stdout, b"101\n299\n")

    def test_kept_continuations_with_bool_arguments(self):
        self.source('class Gate {\n    waiting = none\n    int seen = 0\n    handle {\n        Wait(bool loud, int n), k => {\n            if loud { seen += n }\n            waiting = k\n        }\n        Go(), k => {\n            r = waiting\n            r()\n            k(seen)\n        }\n    }\n}\nworker() {\n    perform Wait(true, 5)\n    perform Wait(false, 7)\n    perform Wait(true, 9)\n}\napply (g = Gate()) {\n    c = start(worker)\n    c()\n    print(perform Go())\n    print(perform Go())\n}\n')
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"5\n14\n")

    def test_handler_lists_of_numbers(self):
        source = 'class Book {\n    list(int) ids = []\n    list(bool) flags = []\n    int total = 0\n    handle {\n        Add(int x), k => {\n            ids.append(x)\n            flags.append(x % 2 == 0)\n            k()\n        }\n        Sum(), k => {\n            total = 0\n            i = 0\n            while i < ids.len() {\n                if flags[i] { total += ids[i] }\n                i += 1\n            }\n            ids[0] += 100\n            k(total)\n        }\n        First(), k => k(ids.pop(0))\n    }\n}\n\napply (b = Book()) {\n    perform Add(3)\n    perform Add(4)\n    perform Add(10)\n    print(perform Sum())\n    print(perform First())\n    print(perform First())\n}\n'
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"14\n103\n4\n")
        self.source(source.replace("print(perform First())\n    print(perform First())", "print(perform First())\n" * 4))
        self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)
        self.source(source.replace("ids[0] += 100", "ids[5] += 100"))
        self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)

    def test_started_functions_return_values(self):
        self.source('class Turns {\n    ready = []\n    int sum = 0\n    bool paused = false\n    handle {\n        Pause(), k => {\n            paused = true\n            ready.append(k)\n        }\n        Run(), k => {\n            while ready.len() > 0 {\n                paused = false\n                v = ready.pop(0)()\n                if !paused { sum += v }\n            }\n            k(sum)\n        }\n    }\n}\n\njob(int id) {\n    perform Pause()\n    return id * 2\n}\n\napply (t = Turns()) {\n    a = start(job, 5)\n    b = start(job, 7)\n    print(a())\n    print(b())\n    print(perform Run())\n}\n')
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"0\n0\n24\n")

    def test_values_held_across_a_pause_in_one_expression(self):
        source = 'class Gate {\n    waiting = none\n    handle {\n        Wait(), k => { waiting = k }\n        Go(int v), k => {\n            r = waiting\n            r(v)\n            k()\n        }\n    }\n}\ncalc(int n) { return n * 3 }\nworker(int n) {\n    print(7 + perform Wait())\n    print(calc(n) + perform Wait())\n    print(n * 2 + perform Wait() * 10)\n}\napply (g = Gate()) {\n    c = start(worker, 5)\n    c()\n    perform Go(1)\n    perform Go(2)\n    perform Go(3)\n}\n'
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"8\n17\n40\n")
        self.source(source.replace("    print(calc(n) + perform Wait())\n", "    m = calc(n)\n    print(m + perform Wait())\n")
                    .replace("print(n * 2 + perform Wait() * 10)", "d = n * 2\n    print(d + perform Wait() * 10)"))
        self.assertEqual(self.command("run").stdout, b"8\n17\n40\n")
        self.source('class Gate {\n    waiting = none\n    handle {\n        Wait(), k => { waiting = k }\n        Go(int v), k => {\n            r = waiting\n            r(v)\n            k()\n        }\n    }\n}\ncalc(int n) { return n * 3 }\nworker(int n) {\n    print(7 + perform Wait())\n    print(calc(n) + perform Wait())\n    print(n * 2 + perform Wait() * 10)\n    print("sum", calc(n + 1), perform Wait(), n - 1)\n}\napply (g = Gate()) {\n    c = start(worker, 5)\n    c()\n    perform Go(1)\n    perform Go(2)\n    perform Go(3)\n    perform Go(4)\n}\n')
        self.assertEqual(self.command("run").stdout, b"8\n17\n40\nsum 18 4 4\n")
        self.reject(source.replace("print(calc(n) + perform Wait())", 'print(str(calc(n)) + "x", perform Wait())'),
                    "a value other than a number, a bool or a record of them computed before an operation")

    def test_continuation_resumed_without_its_handler(self):
        source = 'class Scheduler {\n    ready = []\n    handle {\n        Spawn(task), k => {\n            ready.append(task)\n            k()\n        }\n        Yield(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\nclass Pull {\n    source = none\n    handle { Emit(int x), k => { source = k } }\n}\nsquares(int n) {\n    for i in 1..n { perform Emit(i * i) }\n}\njob() {\n    print(1)\n    perform Yield()\n    print(2)\n}\napply (s = Scheduler()) {\n    perform Spawn(start(job))\n    apply (p = Pull()) { perform Spawn(start(squares, 3)) }\n    perform Run()\n}\n'
        self.source(source)
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"1\n")
        self.assertIn(b"InvariantFailed", result.stderr)
        self.reject(source.replace("    perform Spawn(start(job))\n", "").replace("apply (p = Pull()) { perform Spawn(start(squares, 3)) }",
                                   "perform Spawn(start(squares, 3))"), "outside the apply block of its handler")

    def test_tasks_keep_the_handlers_of_their_spawn(self):
        self.source('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => {\n            ready.append(k)\n        }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\nclass Loud { handle { Say(int n), k => { print("loud", n); k() } } }\nclass Quiet { handle { Say(int n), k => { print("quiet", n); k() } } }\njob(int n) {\n    perform Say(n)\n    perform Pause()\n    perform Say(n + 10)\n}\napply (s = Sched()) {\n    apply (l = Loud()) {\n        apply (q = Quiet()) { spawn job(1) }\n        spawn job(2)\n        perform Run()\n    }\n}\n')
        self.assertEqual(self.command("run").stdout, b"quiet 1\nloud 2\nquiet 11\nloud 12\n")

    def test_pausing_functions_return_records(self):
        self.source('dataclass Pair { int a; int b }\nclass H {\n    saved = none\n    handle {\n        Wait(), k => { saved = k }\n        Go(int v), k => {\n            saved(v)\n            k()\n        }\n    }\n}\nfetch(int base) {\n    x = perform Wait()\n    return Pair(base, x)\n}\njob(int n) {\n    p = fetch(n)\n    print(p.a, p.b)\n    q = fetch(p.b)\n    print(q.a + q.b)\n}\napply (h = H()) {\n    c = start(job, 3)\n    c()\n    perform Go(5)\n    perform Go(9)\n}\n')
        self.assertEqual(self.command("run").stdout, b"3 5\n14\n")
        self.source('dataclass Pair { int a; int b }\nclass H {\n    saved = none\n    handle {\n        Wait(), k => { saved = k }\n        Go(int v), k => {\n            saved(v)\n            k()\n        }\n    }\n}\nPair fetch(int base) {\n    x = perform Wait()\n    return Pair(base, x)\n}\njob(int n) {\n    p = fetch(n)\n    print(p.a, p.b)\n    fetch(1)\n    q = fetch(p.b)\n    print(q.a + q.b)\n}\napply (h = H()) {\n    c = start(job, 3)\n    c()\n    perform Go(5)\n    perform Go(4)\n    perform Go(9)\n}\n')
        self.assertEqual(self.command("run").stdout, b"3 5\n14\n")

    def test_recursive_functions_that_pause(self):
        self.source('class Visitor {\n    saved = none\n    handle {\n        Visit(int n), k => {\n            print("visit", n)\n            saved = k\n        }\n        Next(), k => {\n            saved()\n            k()\n        }\n    }\n}\nwalk(int lo, int hi) recursion(4) {\n    if lo > hi { return }\n    mid = floordiv(lo + hi, 2)\n    walk(lo, mid - 1)\n    perform Visit(mid)\n    walk(mid + 1, hi)\n}\njob() {\n    walk(1, 7)\n    print("done")\n}\napply (v = Visitor()) {\n    t = start(job)\n    t()\n    for i in 1..7 { perform Next() }\n}\n')
        self.assertEqual(self.command("run").stdout, b"visit 1\nvisit 2\nvisit 3\nvisit 4\nvisit 5\nvisit 6\nvisit 7\ndone\n")
        self.source('class Visitor {\n    saved = none\n    handle {\n        Visit(int n), k => {\n            print("visit", n)\n            saved = k\n        }\n        Next(), k => {\n            saved()\n            k()\n        }\n    }\n}\nwalk(int lo, int hi) recursion(4) {\n    if lo > hi { return }\n    mid = floordiv(lo + hi, 2)\n    walk(lo, mid - 1)\n    perform Visit(mid)\n    walk(mid + 1, hi)\n}\njob() {\n    walk(1, 15)\n    print("done")\n}\napply (v = Visitor()) {\n    t = start(job)\n    t()\n    for i in 1..15 { perform Next() }\n}\n')
        self.assertIn(b"RecursionLimitExceeded", self.command("run", status=1).stderr)
        self.source('class Ask {\n    saved = none\n    handle {\n        Get(int n), k => { saved = k }\n        Give(int v), k => {\n            saved(v)\n            k()\n        }\n    }\n}\nint panic sum_to(int n) recursion(5) {\n    if n == 0 { return 0 }\n    x = perform Get(n)\n    rest = sum_to(n - 1)\n    return x + rest\n}\njob() { print("total", sum_to(3)) }\napply (a = Ask()) {\n    t = start(job)\n    t()\n    perform Give(10)\n    perform Give(20)\n    perform Give(30)\n}\n')
        self.assertEqual(self.command("run").stdout, b"total 60\n")
        self.reject('class Ask {\n    saved = none\n    handle {\n        Get(int n), k => { saved = k }\n        Give(int v), k => {\n            saved(v)\n            k()\n        }\n    }\n}\nsum_to(int n) recursion(5) {\n    if n == 0 { return 0 }\n    x = perform Get(n)\n    rest = sum_to(n - 1)\n    return x + rest\n}\njob() { print("total", sum_to(3)) }\napply (a = Ask()) {\n    t = start(job)\n    t()\n    perform Give(10)\n    perform Give(20)\n    perform Give(30)\n}\n', "calls itself and returns a value without a declared result type")
        self.reject('class Visitor {\n    saved = none\n    handle {\n        Visit(int n), k => {\n            print("visit", n)\n            saved = k\n        }\n        Next(), k => {\n            saved()\n            k()\n        }\n    }\n}\nwalk(int lo, int hi) {\n    if lo > hi { return }\n    mid = floordiv(lo + hi, 2)\n    walk(lo, mid - 1)\n    perform Visit(mid)\n    walk(mid + 1, hi)\n}\njob() {\n    walk(1, 7)\n    print("done")\n}\napply (v = Visitor()) {\n    t = start(job)\n    t()\n    for i in 1..7 { perform Next() }\n}\n', "calls itself without a recursion(n) limit")

    def test_schedulers_installed_under_several_contexts(self):
        self.source('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\nclass Plain { handle { Say(int n), k => { print("plain", n); k() } } }\nclass Fancy { handle { Say(int n), k => { print("fancy", n); k() } } }\njob(int n) {\n    perform Say(n)\n    perform Pause()\n    perform Say(n + 100)\n}\nrun_two(int base) {\n    apply (s = Sched()) {\n        spawn job(base)\n        spawn job(base + 1)\n        perform Run()\n    }\n}\napply (p = Plain()) { run_two(1) }\napply (f = Fancy()) { run_two(10) }\napply (p = Plain()) { run_two(20) }\n')
        self.assertEqual(self.command("run").stdout,
                         b"plain 1\nplain 2\nplain 101\nplain 102\nfancy 10\nfancy 11\nfancy 110\nfancy 111\n"
                         b"plain 20\nplain 21\nplain 120\nplain 121\n")

    def test_continuations_resumed_with_records(self):
        self.source('dataclass Reply {\n    int status\n    bool cached\n}\nclass Net {\n    waiting = none\n    handle {\n        Fetch(int path), k => {\n            print("fetch", path)\n            waiting = k\n        }\n        Deliver(int code), k => {\n            waiting(Reply(code, code > 300))\n            k()\n        }\n    }\n}\npage(int path) {\n    Reply r = perform Fetch(path)\n    print(r.status, r.cached)\n    Reply again = perform Fetch(path + 1)\n    print(again.status + r.status, again.cached)\n}\napply (n = Net()) {\n    p = start(page, 4)\n    p()\n    perform Deliver(200)\n    perform Deliver(404)\n}\n')
        self.assertEqual(self.command("run").stdout, b"fetch 4\n200 false\nfetch 5\n604 true\n")
        self.source('dataclass Reply {\n    int status\n    bool cached\n}\nclass Net {\n    waiting = none\n    handle {\n        Fetch(int path), k => {\n            print("fetch", path)\n            waiting = k\n        }\n        Deliver(int code), k => {\n            waiting(code)\n            k()\n        }\n    }\n}\npage(int path) {\n    Reply r = perform Fetch(path)\n    print(r.status, r.cached)\n    Reply again = perform Fetch(path + 1)\n    print(again.status + r.status, again.cached)\n}\napply (n = Net()) {\n    p = start(page, 4)\n    p()\n    perform Deliver(200)\n    perform Deliver(404)\n}\n')
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"fetch 4\n")
        self.assertIn(b"InvariantFailed", result.stderr)
        self.reject('dataclass Big { int a; int b; int c; int d; int e; int f; int g }\nclass H {\n    w = none\n    handle {\n        Get(), k => { w = k }\n        Put(), k => {\n            w(Big(1, 2, 3, 4, 5, 6, 7))\n            k()\n        }\n    }\n}\njob() {\n    Big b = perform Get()\n    print(b.g)\n}\napply (h = H()) {\n    t = start(job)\n    t()\n    perform Put()\n}\n', "a record resume value larger than 6 words")

    def test_handler_lists_pop_any_item(self):
        self.source('class Poll {\n    parked = []\n    list(int) fds = []\n    handle {\n        Await(int fd), k => {\n            parked.append(k)\n            fds.append(fd)\n        }\n        Ready(int fd), k => {\n            mut i = 0\n            mut found = -1\n            while i < fds.len() {\n                if fds[i] == fd { found = i }\n                i += 1\n            }\n            if found >= 0 {\n                fds.pop(found)\n                parked.pop(found)()\n            }\n            k()\n        }\n        Count(), k => k(fds.len())\n    }\n}\nconn(int fd) {\n    perform Await(fd)\n    print("ready", fd)\n    perform Await(fd + 100)\n    print("again", fd)\n}\napply (p = Poll()) {\n    for fd in 1..4 {\n        let c = start(conn, fd)\n        c()\n    }\n    perform Ready(3)\n    perform Ready(1)\n    perform Ready(103)\n    perform Ready(4)\n    perform Ready(2)\n    perform Ready(9)\n    print("left", perform Count())\n}\n')
        self.assertEqual(self.command("run").stdout, b"ready 3\nready 1\nagain 3\nready 4\nready 2\nleft 3\n")

    def test_started_functions_return_bools_and_records(self):
        self.source('dataclass Score {\n    int points\n    bool win\n}\nclass Turns {\n    waiting = none\n    handle {\n        Pause(), k => { waiting = k }\n        Finish(), k => {\n            Score s = waiting()\n            print("score", s.points, s.win)\n            k()\n        }\n        Check(), k => {\n            bool ok = waiting()\n            print("check", ok)\n            k()\n        }\n    }\n}\nplay(int seed) {\n    perform Pause()\n    return Score(seed * 3, seed > 2)\n}\neven(int n) {\n    perform Pause()\n    return n % 2 == 0\n}\napply (t = Turns()) {\n    a = start(play, 4)\n    Score early = a()\n    print("early", early.points, early.win)\n    perform Finish()\n    b = start(even, 6)\n    b()\n    perform Check()\n    c = start(even, 7)\n    c()\n    perform Check()\n}\n')
        self.assertEqual(self.command("run").stdout, b"early 0 false\nscore 12 true\ncheck true\ncheck false\n")

    def test_tasks_from_another_module(self):
        (self.work / "jobs.q").write_text(
            "class Sched {\n    ready = []\n    handle {\n"
            "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
            "        Pause(), k => { ready.append(k) }\n"
            "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
            "    }\n}\n"
            "worker(int n) {\n    print(\"worker\", n)\n    perform Pause()\n    print(\"done\", n)\n}\n")
        self.output('#from "jobs.q" import Sched, worker\n'
                    "local(int n) {\n    perform Pause()\n    print(\"local\", n)\n}\n"
                    "apply (s = Sched()) {\n    spawn worker(1)\n    spawn local(2)\n    perform Run()\n}\n",
                    "worker 1\ndone 1\nlocal 2\n")
        self.output('#import "jobs.q" as jobs\n'
                    "apply (s = jobs.Sched()) {\n    spawn jobs.worker(5)\n    k = start(jobs.worker, 6)\n"
                    "    perform Spawn(k)\n    perform Run()\n}\n",
                    "worker 5\nworker 6\ndone 5\ndone 6\n")
        for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator(arch)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"worker 5\nworker 6\ndone 5\ndone 6\n")

    def test_started_functions_declare_their_outcomes(self):
        sched = ("class Sched {\n    ready = []\n    handle {\n"
                 "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                 "        Pause(), k => { ready.append(k) }\n"
                 "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                 "    }\n}\n"
                 "int err risky(int x) {\n    if x > 5 { return err(\"too big\") }\n    return x\n}\n")
        run = "apply (s = Sched()) {\n    spawn job(1)\n    perform Run()\n}\n"
        self.reject(sched + "int job(int x) {\n    perform Pause()\n    return risky(x)\n}\n" + run,
                    "'job' can propagate an undeclared outcome, add 'err'")
        self.reject(sched + "int helper(int x) {\n    perform Pause()\n    return risky(x)\n}\n"
                    "job(int x) {\n    v = helper(x)\n    print(\"got\", v)\n}\n" + run,
                    "'helper' can propagate an undeclared outcome, add 'err'")
        self.output(sched + "int err helper(int x) {\n    perform Pause()\n    return risky(x)\n}\n"
                    "int job(int x) {\n    v = perform Pause()\n    if v > x { return v }\n    return x\n}\n"
                    "other(int x) {\n    v = helper(x)\n    print(\"got\", v)\n}\n"
                    "apply (s = Sched()) {\n    spawn job(1)\n    spawn other(2)\n    perform Run()\n}\n",
                    "got 2\n")

    def test_tasks_spawned_after_the_scheduler_ran(self):
        self.output("class Scheduler {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "class Console { handle { Log(int n), k => { print(\"console\", n); k() } } }\n"
                    "class Audit { handle { Log(int n), k => { print(\"audit\", n); k() } } }\n"
                    "step(int id) {\n    perform Log(id)\n    perform Pause()\n    perform Log(id * 10)\n}\n"
                    "apply (s = Scheduler()) {\n    apply (c = Console()) {\n        spawn step(1)\n        perform Run()\n"
                    "        apply (a = Audit()) { spawn step(2) }\n        spawn step(3)\n        perform Run()\n    }\n}\n",
                    "console 1\nconsole 10\naudit 2\nconsole 3\naudit 20\nconsole 30\n")
        self.output("class Scheduler {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "class Console { handle { Log(int n), k => { print(\"console\", n); k() } } }\n"
                    "leaf(int n) {\n    perform Pause()\n    perform Log(n)\n}\n"
                    "middle(int n) {\n    spawn leaf(n + 1)\n}\n"
                    "top(int n) {\n    spawn middle(n + 1)\n}\n"
                    "apply (s = Scheduler()) {\n    apply (c = Console()) {\n        spawn middle(1)\n        perform Run()\n"
                    "        spawn top(10)\n        perform Run()\n    }\n}\n",
                    "console 2\nconsole 12\n")

    def test_yield_without_a_value_is_an_operation(self):
        self.output('class Tick { handle { Yield(), k => { print("tick"); k() } } }\n'
                    "work(int n) {\n    perform Yield()\n    return n + 1\n}\n"
                    "apply (t = Tick()) { print(work(1)) }\n", "tick\n2\n")
        self.output("class Sched {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Yield(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "int panic helper(int n) {\n    perform Yield()\n    return n * 2\n}\n"
                    "job(int n) {\n    print(\"start\", n)\n    v = helper(n)\n    print(\"got\", v)\n}\n"
                    "apply (s = Sched()) {\n    spawn job(1)\n    spawn job(2)\n    perform Run()\n}\n",
                    "start 1\nstart 2\ngot 2\ngot 4\n")

    def test_contracts_of_functions_that_pause(self):
        sched = ("class Sched {\n    ready = []\n    handle {\n"
                 "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                 "        Pause(), k => { ready.append(k) }\n"
                 "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                 "    }\n}\n")
        def program(helper, job, first, second):
            return (sched + helper + "\n" + job + "\n"
                    f"apply (s = Sched()) {{\n    spawn job({first})\n    spawn job({second})\n    perform Run()\n}}\n")
        helper = "int panic helper(int n) requires n > 0 ensures result > n {\n    perform Pause()\n    return n * 2\n}"
        job = "job(int n) requires n < 10 {\n    print(\"start\", n)\n    perform Pause()\n    print(\"got\", helper(n))\n}"
        self.output(program(helper, job, 1, 2), "start 1\nstart 2\ngot 2\ngot 4\n")
        self.source(program(helper, job, 1, 12))
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"start 1\n")
        self.assertIn(b"PreconditionFailed", result.stderr)
        self.source(program(helper.replace("result > n", "result > n * 3"), job, 1, 2))
        self.assertIn(b"PostconditionFailed", self.command("run", status=1).stderr)
        self.source(program(helper.replace("n > 0", "n > 1"), job, 1, 2))
        self.assertIn(b"PreconditionFailed", self.command("run", status=1).stderr)

    def test_tasks_keep_stored_generators_across_pauses(self):
        self.output("class Sched {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "count(int n) {\n    for i in 1..n { perform Yield(i * 10) }\n}\n"
                    "job(int id) {\n    let g = count(3)\n    for x in g {\n        print(id, x)\n        perform Pause()\n    }\n"
                    "    print(id, \"rest\", g.next() ?? -1)\n}\n"
                    "apply (s = Sched()) {\n    spawn job(1)\n    spawn job(2)\n    perform Run()\n}\n",
                    "1 10\n2 10\n1 20\n2 20\n1 30\n2 30\n1 rest -1\n2 rest -1\n")

    def test_untyped_tasks_spawned_by_tasks_under_inner_handlers(self):
        self.output("""class Sched {
    ready = []
    handle {
        Spawn(t), k => {
            ready.append(t)
            k()
        }
        Pause(), k => { ready.append(k) }
        Run(), k => {
            while ready.len() > 0 { ready.pop(0)() }
            k()
        }
    }
}
class Console { handle { Log(int n), k => { print("console", n); k() } } }
class Audit { handle { Log(int n), k => { print("audit", n); k() } } }
leaf(x) {
    perform Pause()
    perform Log(x)
}
middle(int x) {
    spawn leaf(x + 1)
    print("middle", x)
}
apply (s = Sched()) {
    apply (c = Console()) {
        apply (a = Audit()) { spawn middle(10) }
        spawn middle(20)
        perform Run()
    }
}
""", "middle 10\nmiddle 20\naudit 11\nconsole 21\n")

    def test_started_functions_without_declared_parameter_types(self):
        sched = ("class Sched {\n    ready = []\n    handle {\n"
                 "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                 "        Pause(), k => { ready.append(k) }\n"
                 "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                 "    }\n}\n")
        self.output(sched + "ping(n, loud) {\n    if loud { print(\"ping\", n) }\n    perform Pause()\n    print(\"done\", n)\n}\n"
                    "relay(n) {\n    spawn ping(n + 1, true)\n}\n"
                    "apply (s = Sched()) {\n    spawn ping(1, false)\n    spawn relay(5)\n    perform Run()\n}\n",
                    "done 1\nping 6\ndone 6\n")
        self.output(sched + "leaf(n) {\n    perform Pause()\n    print(\"leaf\", n)\n}\n"
                    "middle(n) {\n    perform Pause()\n    spawn leaf(n * 2)\n}\n"
                    "apply (s = Sched()) {\n    spawn middle(3)\n    perform Run()\n}\n", "leaf 6\n")

    def test_tasks_use_generator_and_pausing_methods(self):
        src = ('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\ndataclass Counter {\n    int base\n    int step\n    int panic tick(int n) {\n        perform Pause()\n        return base + n * step\n    }\n    ticks(int n) {\n        for i in 1..n { perform Yield(base + i * step) }\n    }\n}\njob(int id) {\n    c = Counter(id * 100, id)\n    print(id, c.tick(1))\n    for t in c.ticks(2) {\n        print(id, "t", t)\n        perform Pause()\n    }\n    let g = c.ticks(3)\n    perform Pause()\n    print(id, "g", g.next() ?? -1, g.next() ?? -1)\n}\napply (s = Sched()) {\n    spawn job(1)\n    spawn job(2)\n    perform Run()\n}\n')
        self.output(src, "1 101\n1 t 101\n2 202\n2 t 202\n1 t 102\n2 t 204\n1 g 101 102\n2 g 202 204\n")

    def test_tasks_with_many_pauses(self):
        lines = ["class Sched {", "    ready = []", "    handle {",
                 "        Spawn(t), k => {", "            ready.append(t)", "            k()", "        }",
                 "        Pause(), k => { ready.append(k) }",
                 "        Run(), k => {", "            while ready.len() > 0 { ready.pop(0)() }", "            k()", "        }",
                 "    }", "}", "job(int x) {"]
        for i in range(120):
            lines.append("    perform Pause()")
            if i % 40 == 0: lines.append(f"    print(x, {i})")
        lines += ["    print(\"end\", x)", "}", "apply (s = Sched()) {", "    spawn job(1)", "    spawn job(2)",
                  "    perform Run()", "}"]
        self.output("\n".join(lines) + "\n", "1 0\n2 0\n1 40\n2 40\n1 80\n2 80\nend 1\nend 2\n")

    def test_tasks_take_capturing_lambdas_as_arguments(self):
        self.output('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\ndataclass Pt {\n    int a\n    int b\n}\ntwice(f, int n) {\n    spawn f(n)\n    perform Pause()\n    spawn f(n + 1)\n}\nmake(int base) {\n    k = base * 10\n    p = Pt(base, 2)\n    spawn twice((int x) {\n        perform Pause()\n        print("closure", x + k, p.a * p.b)\n    }, base)\n}\napply (s = Sched()) {\n    make(1)\n    make(5)\n    perform Run()\n}\n', "closure 11 2\nclosure 55 10\nclosure 12 2\nclosure 56 10\n")

    def test_tasks_take_named_functions_as_arguments(self):
        self.output('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\ndataclass Pt {\n    int a\n    int b\n}\nsquare(int x) {\n    perform Pause()\n    print("square", x * x)\n}\nshift(Pt p) {\n    perform Pause()\n    print("shift", p.a + p.b)\n}\ntwice(f, int n) {\n    spawn f(n)\n    perform Pause()\n    spawn f(n + 1)\n}\nonce(g, Pt p) {\n    spawn g(p)\n}\napply (s = Sched()) {\n    spawn twice(square, 3)\n    spawn twice(square, 10)\n    spawn once(shift, Pt(1, 2))\n    perform Run()\n}\n', "square 9\nsquare 100\nshift 3\nsquare 16\nsquare 121\n")
        self.reject('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\ndataclass Pt {\n    int a\n    int b\n}\nsquare(int x) {\n    perform Pause()\n    print("square", x * x)\n}\nshift(Pt p) {\n    perform Pause()\n    print("shift", p.a + p.b)\n}\ntwice(f, int n) {\n    spawn f(n)\n    perform Pause()\n    spawn f(n + 1)\n}\nonce(g, Pt p) {\n    spawn g(p)\n}\napply (s = Sched()) {\n    spawn twice(square, 3)\n    spawn twice(square, 10)\n    k = \"seven\"\n    spawn once((Pt q) { print(q.a, k) }, Pt(1, 2))\n    perform Run()\n}\n',
                    "starting a function with an argument other than a number, bool, record of them or function that captures only those")

    def test_tasks_make_and_spawn_lambdas(self):
        self.output("class Sched {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "other(int z) {\n    perform Pause()\n    print(\"other\", z)\n}\n"
                    "job(int x) {\n    h = (int y) {\n        perform Pause()\n        print(\"lambda\", y + x)\n    }\n"
                    "    hop = (int y) { spawn other(y + x) }\n    perform Pause()\n    spawn h(1)\n    spawn hop(2)\n"
                    "    print(\"job\", x)\n}\n"
                    "apply (s = Sched()) {\n    spawn job(10)\n    spawn job(20)\n    perform Run()\n}\n",
                    "job 10\njob 20\nlambda 11\nlambda 21\nother 12\nother 22\n")
    def test_uncalled_functions_with_spawned_lambdas(self):
        self.output('class Sched {\n    ready = []\n    handle {\n        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n        Pause(), k => { ready.append(k) }\n        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n    }\n}\nclass H { handle { Log(int v), k => { print("log", v); k() } } }\nother(int z) {\n    print("other", z)\n}\njob(int x) {\n    apply (a = H()) {\n        perform Pause()\n    }\n    h = (int y) { spawn other(y + x) }\n    spawn h(8)\n}\napply (s = Sched()) {\n    spawn other(1)\n    perform Run()\n}\n', "other 1\n")

    def test_handled_programs_match_variants_without_fields(self):
        self.output('class Stop {\n    handle {\n        Halt(), k => { k() }\n    }\n}\nunion Op { Load(int v); Halt() }\ndescribe(list(Op) ops) {\n    for op in ops {\n        match op {\n            Load(v) => print("load", v)\n            Halt() => print("halt")\n        }\n    }\n}\napply (s = Stop()) {\n    describe([Load(3), Halt()])\n}\n', "load 3\nhalt\n")

    def test_arms_resume_with_become(self):
        self.output("""class Sched {
    handle {
        Run(), k => { become k() }
        Step(int n), k => {
            if n > 1 { print("big", n); become k() }
            print("small", n)
            become k()
        }
    }
}
apply (s = Sched()) {
    perform Run()
    perform Step(1)
    perform Step(2)
    print("after")
}
""", "small 1\nbig 2\nafter\n")

    def test_lambda_tasks_spawn_other_tasks(self):
        self.output("class Sched {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "job(int x) {\n    perform Pause()\n    print(\"job\", x)\n}\n"
                    "batch(int base) {\n    h = (int y) { spawn job(y + base) }\n    spawn h(1)\n}\n"
                    "apply (s = Sched()) {\n    batch(10)\n    batch(20)\n    perform Run()\n}\n",
                    "job 11\njob 21\n")

    def test_spawned_lambda_locals_count_as_used(self):
        self.source("class Sched {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "apply (s = Sched()) {\n    greet = (int n) {\n        perform Pause()\n        print(\"hello\", n)\n    }\n"
                    "    spawn greet(1)\n    perform Run()\n}\n")
        self.assertNotIn(b"unused variable 'greet'", self.command("check").stderr)

    def test_imported_helpers_spawn_functions_they_are_given(self):
        (self.work / "jobs.q").write_text(
            "class Sched {\n    ready = []\n    handle {\n"
            "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
            "        Pause(), k => { ready.append(k) }\n"
            "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
            "    }\n}\n"
            "launch(f, int x) {\n    spawn f(x)\n}\n"
            "worker(int n) {\n    perform Pause()\n    print(\"worker\", n)\n}\n")
        mine = "mine(int n) {\n    perform Pause()\n    print(\"mine\", n)\n}\n"
        self.output('#from "jobs.q" import Sched, launch, worker\n' + mine +
                    "apply (s = Sched()) {\n    launch(mine, 1)\n    launch(worker, 2)\n    perform Run()\n}\n",
                    "mine 1\nworker 2\n")
        self.output('#import "jobs.q" as jobs\n' + mine +
                    "apply (s = jobs.Sched()) {\n    jobs.launch(mine, 3)\n    perform Run()\n}\n", "mine 3\n")

    def test_tasks_spawned_from_parameters_holding_functions(self):
        sched = ("class Sched {\n    ready = []\n    saved = none\n    handle {\n"
                 "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                 "        Pause(), k => { ready.append(k) }\n"
                 "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                 "    }\n}\n")
        jobs = ("job(int x) {\n    perform Pause()\n    print(\"job\", x)\n}\n"
                "other(int x) {\n    print(\"other\", x)\n    perform Pause()\n    print(\"other done\", x)\n}\n")
        self.output(sched + jobs + "launch(f, int x) {\n    spawn f(x)\n}\n"
                    "twice(g, int x) {\n    launch(g, x)\n    launch(g, x + 1)\n}\n"
                    "begin(f, int x) {\n    t = start(f, x)\n    t()\n}\n"
                    "apply (s = Sched()) {\n    launch(job, 1)\n    twice(other, 5)\n    begin(job, 9)\n    perform Run()\n}\n",
                    "other 5\nother 6\njob 9\njob 1\nother done 5\nother done 6\n")
        self.output(sched + jobs + "launch(job, int x) {\n    spawn job(x)\n}\n"
                    "apply (s = Sched()) {\n    launch(other, 3)\n    perform Run()\n}\n", "other 3\nother done 3\n")
        self.output(sched + jobs + "run(int x) {\n    h = other\n    spawn h(x)\n}\n"
                    "apply (s = Sched()) {\n    g = job\n    spawn g(1)\n    run(2)\n    perform Run()\n}\n",
                    "other 2\njob 1\nother done 2\n")
        self.output(sched + jobs + "apply (s = Sched()) {\n    g = (int x) {\n        perform Pause()\n        print(\"lambda\", x)\n    }\n"
                    "    spawn g(1)\n    launch((int x) { print(\"passed\", x) }, 2)\n    perform Run()\n}\n"
                    "launch(f, int x) {\n    spawn f(x)\n}\n", "passed 2\nlambda 1\n")
        self.output(sched + jobs + "helper(int base) {\n    k = base * 10\n    h = (int x) {\n        perform Pause()\n        print(\"helper\", x + k)\n    }\n"
                    "    spawn h(base)\n}\n"
                    "apply (s = Sched()) {\n    n = 3\n    g = (int x) { print(x + n) }\n    spawn g(1)\n    helper(1)\n    helper(2)\n    perform Run()\n}\n",
                    "4\nhelper 11\nhelper 22\n")
        self.reject(sched + jobs + "apply (s = Sched()) {\n    mut total = 0\n    let g = (int x) {\n        perform Pause()\n        total += x\n    }\n"
                    "    spawn g(1)\n    perform Run()\n    print(total)\n}\n",
                    "starting a lambda that changes 'total', which it captures")

    def test_tasks_with_declared_record_parameters(self):
        self.output("dataclass Pt {\n    int a\n    int b\n}\n"
                    "class Sched {\n    ready = []\n    handle {\n"
                    "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                    "        Pause(), k => { ready.append(k) }\n"
                    "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                    "    }\n}\n"
                    "job(Pt p, int n) {\n    perform Pause()\n    print(p.a + p.b, n)\n}\n"
                    "apply (s = Sched()) {\n    spawn job(Pt(2, 3), 1)\n    spawn job(Pt(10, 20), 2)\n    perform Run()\n}\n",
                    "5 1\n30 2\n")

    def test_tasks_keep_text_literals_across_pauses(self):
        sched = ("class Sched {\n    ready = []\n    handle {\n"
                 "        Spawn(t), k => {\n            ready.append(t)\n            k()\n        }\n"
                 "        Pause(), k => { ready.append(k) }\n"
                 "        Run(), k => {\n            while ready.len() > 0 { ready.pop(0)() }\n            k()\n        }\n"
                 "    }\n}\n")
        run = "apply (s = Sched()) {\n    spawn job(1)\n    spawn job(2)\n    perform Run()\n}\n"
        self.output(sched + "inner(int x) {\n    word = \"inner\"\n    perform Pause()\n    print(word, x)\n}\n"
                    "job(int x) {\n    name = \"job\"\n    for i in 0..1 {\n        perform Pause()\n        print(name, x, i)\n    }\n"
                    "    inner(x)\n    print(name, x)\n}\n" + run,
                    "job 1 0\njob 2 0\njob 1 1\njob 2 1\ninner 1\njob 1\ninner 2\njob 2\n")
        self.reject(sched + "job(int x) {\n    name = \"first\"\n    for i in 0..1 {\n        perform Pause()\n"
                    "        print(name, i)\n        name = \"second\"\n    }\n}\n" + run,
                    "text from a literal that is not reassigned")
        self.reject(sched + "job(int x) {\n    name = \"n\" + str(x)\n    perform Pause()\n    print(name)\n}\n" + run,
                    "a task keeping a value other than a number, bool, record of them or text from a literal that is not reassigned, across a pause")

    def test_schedulers_installed_under_many_outer_handlers(self):
        count = 20
        lines = ["class Sched {", "    ready = []", "    handle {",
                 "        Spawn(t), k => {", "            ready.append(t)", "            k()", "        }",
                 "        Pause(), k => { ready.append(k) }",
                 "        Run(), k => {", "            while ready.len() > 0 { ready.pop(0)() }", "            k()", "        }",
                 "    }", "}"]
        lines += [f"class H{i} {{ handle {{ Log(int v), k => {{ print({i}, v); k() }} }} }}" for i in range(count)]
        lines += ["job(int x) {", "    perform Pause()", "    perform Log(x)", "}",
                  "batch(int x) {", "    apply (s = Sched()) {", "        spawn job(x)", "        spawn job(x + 100)",
                  "        perform Run()", "    }", "}"]
        lines += [f"apply (h{i} = H{i}()) {{ batch({i}) }}" for i in range(count)]
        self.output("\n".join(lines) + "\n", "".join(f"{i} {i}\n{i} {i + 100}\n" for i in range(count)))

    def test_tasks_spawned_under_many_handler_sets(self):
        def program(count):
            lines = ["class Sched {", "    ready = []", "    handle {",
                     "        Spawn(t), k => {", "            ready.append(t)", "            k()", "        }",
                     "        Pause(), k => { ready.append(k) }",
                     "        Run(), k => {", "            while ready.len() > 0 { ready.pop(0)() }", "            k()", "        }",
                     "    }", "}"]
            lines += [f"class H{i} {{ handle {{ Log(int v), k => {{ print({i}, v); k() }} }} }}" for i in range(count)]
            lines += ["job(int x) {", "    perform Pause()", "    perform Log(x)", "}", "apply (s = Sched()) {"]
            lines += [f"    apply (h{i} = H{i}()) {{ spawn job({i * 10}) }}" for i in range(count)]
            lines += ["    apply (h = H0()) { perform Run() }", "}"]
            return "\n".join(lines) + "\n"
        self.output(program(64), "".join(f"{i} {i * 10}\n" for i in range(64)))
        self.reject(program(65), "starting functions under more than 64 different sets of handlers")

    def test_many_started_functions_and_keeping_arms(self):
        count = 40
        lines = ["class Sched {", "    ready = []", "    handle {",
                 "        Spawn(t), k => {", "            ready.append(t)", "            k()", "        }"]
        for i in range(count):
            lines += [f"        Wait{i}(int v), k => {{", "            ready.append(k)", "        }"]
        lines += ["        Run(), k => {", "            while ready.len() > 0 { ready.pop(0)() }", "            k()", "        }",
                  "    }", "}"]
        for i in range(count):
            lines += [f"job{i}(int x) {{", f"    perform Wait{i}(x)", f"    print({i}, x)", "}"]
        lines += ["apply (s = Sched()) {"] + [f"    spawn job{i}({i * 2})" for i in range(count)] + ["    perform Run()", "}"]
        self.output("\n".join(lines) + "\n", "".join(f"{i} {i * 2}\n" for i in range(count)))

    def test_uncalled_functions_that_perform(self):
        self.source("class Log { handle { Note(int n), k => { print(n); k() } } }\n"
                    "unused(int n) { perform Note(n) }\nalso_unused() { unused(2) }\n"
                    "apply (l = Log()) { perform Note(1) }\n")
        result = self.command("run")
        self.assertEqual(result.stdout, b"1\n")
        self.assertIn(b"unused function 'unused'", result.stderr)
        self.reject("used(int n) { perform Note(n) }\nused(1)\n", "no enclosing handler accepts 'Note'")

    def test_methods_that_pause(self):
        self.source('class Poller {\n    waiting = []\n    list(int) fds = []\n    handle {\n        Await(int fd), k => {\n            waiting.append(k)\n            fds.append(fd)\n        }\n        Wake(), k => {\n            while waiting.len() > 0 {\n                fds.pop(0)\n                waiting.pop(0)()\n            }\n            k()\n        }\n    }\n}\n\nclass Socket {\n    int fd\n    read() {\n        perform Await(fd)\n        return fd * 10\n    }\n    close() { perform Await(-fd) }\n}\n\nclient(int fd) {\n    s = Socket(fd)\n    got = s.read()\n    print(got)\n    s.close()\n    print(-fd)\n}\n\napply (p = Poller()) {\n    a = start(client, 3)\n    b = start(client, 4)\n    a()\n    b()\n    perform Wake()\n    perform Wake()\n}\n')
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"30\n40\n-3\n-4\n")

    def test_continuations_resumed_with_bool_values(self):
        self.source('class H {\n    saved = none\n    handle {\n        Ask(), k => { saved = k }\n        Answer(bool yes), k => {\n            saved(yes)\n            k()\n        }\n    }\n}\njob(int x) {\n    if perform Ask() { print(x) } else { print(-x) }\n}\napply (h = H()) {\n    a = start(job, 3)\n    a()\n    perform Answer(true)\n    b = start(job, 4)\n    b()\n    perform Answer(false)\n}\n')
        self.assertEqual(self.command("run").stdout, b"3\n-4\n")
        self.source('class H {\n    saved = none\n    handle {\n        Ask(int q), k => { saved = k }\n        Answer(bool yes), k => {\n            saved(yes)\n            k()\n        }\n    }\n}\njob(int x) {\n    bool ok = perform Ask(x)\n    while ok && perform Ask(x) { print(x) }\n    if !ok { print(0) }\n}\napply (h = H()) {\n    a = start(job, 3)\n    a()\n    perform Answer(true)\n    perform Answer(true)\n    perform Answer(true)\n    perform Answer(false)\n    b = start(job, 5)\n    b()\n    perform Answer(false)\n}\n')
        self.assertEqual(self.command("run").stdout, b"3\n3\n0\n")
        self.reject('class H {\n    saved = none\n    handle {\n        Ask(), k => { saved = k }\n        Answer(bool yes), k => {\n            saved(yes)\n            k()\n        }\n    }\n}\njob(int x) {\n    got = perform Ask()\n    if got { print(x) } else { print(-x) }\n}\napply (h = H()) {\n    a = start(job, 3)\n    a()\n    perform Answer(true)\n    b = start(job, 4)\n    b()\n    perform Answer(false)\n}\n', "condition requires bool")

    def test_methods_that_pause_change_their_receiver(self):
        self.source('class H { handle { Tick(), k => { k() } } }\nclass Counter {\n    int n\n    bump() {\n        perform Tick()\n        n += 1\n    }\n}\nclass Pair { Counter a; Counter b }\njob(int x) {\n    p = Pair(Counter(x), Counter(10))\n    p.b.bump()\n    p.a.bump()\n    p.b.bump()\n    print(p.a.n, p.b.n)\n}\napply (h = H()) {\n    a = start(job, 3)\n    a()\n}\n')
        self.assertEqual(self.command("run").stdout, b"4 12\n")

    def test_kept_continuations_with_record_arguments(self):
        self.source('dataclass Fd {\n    int id\n    bool write\n}\nclass Loop {\n    saved = none\n    handle {\n        Wait(Fd fd, int tries), k => {\n            print(fd.id, fd.write, tries)\n            saved = k\n        }\n        Go(), k => {\n            saved(fd_count())\n            k()\n        }\n    }\n    fd_count() { return 7 }\n}\njob(int x) {\n    got = perform Wait(Fd(x, x > 2), x * 10)\n    print("done", x, got)\n}\napply (l = Loop()) {\n    a = start(job, 1)\n    a()\n    perform Go()\n    b = start(job, 3)\n    b()\n    perform Go()\n}\n')
        self.assertEqual(self.command("run").stdout, b"1 false 10\ndone 1 7\n3 true 30\ndone 3 7\n")
        self.reject('dataclass Fd {\n    int id\n    str name\n    bool write\n}\nclass Loop {\n    saved = none\n    handle {\n        Wait(Fd fd, int tries), k => {\n            print(fd.id, fd.write, tries)\n            saved = k\n        }\n        Go(), k => {\n            saved(fd_count())\n            k()\n        }\n    }\n    fd_count() { return 7 }\n}\njob(int x) {\n    got = perform Wait(Fd(x, "f", x > 2), x * 10)\n    print("done", x, got)\n}\napply (l = Loop()) {\n    a = start(job, 1)\n    a()\n    perform Go()\n    b = start(job, 3)\n    b()\n    perform Go()\n}\n', "an operation argument other than an integer, a bool or a declared record of them")
        self.source('dataclass Big {\n    int f0\n    int f1\n    int f2\n    int f3\n    int f4\n    int f5\n    int f6\n    int f7\n    int f8\n    int f9\n    int f10\n    int f11\n    int f12\n    int f13\n    int f14\n    int f15\n    int f16\n    int f17\n    int f18\n    int f19\n    int f20\n    int f21\n    int f22\n    int f23\n    int f24\n}\nclass H {\n    saved = none\n    handle {\n        Wait(Big a, Big b, int c), k => {\n            print(a.f0, b.f24, c)\n            saved = k\n        }\n        Go(), k => {\n            saved()\n            k()\n        }\n    }\n}\njob(int x) {\n    y = x + 1\n    z = y * 2\n    perform Wait(Big(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24), Big(100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124), z)\n    print("after", x, y, z)\n}\napply (h = H()) {\n    t = start(job, 4)\n    t()\n    perform Go()\n}\n')
        self.assertEqual(self.command("run").stdout, b"0 124 10\nafter 4 5 10\n")
        self.reject('dataclass Big {\n    int f0\n    int f1\n    int f2\n    int f3\n    int f4\n    int f5\n    int f6\n    int f7\n    int f8\n    int f9\n    int f10\n    int f11\n    int f12\n    int f13\n    int f14\n    int f15\n    int f16\n    int f17\n    int f18\n    int f19\n    int f20\n    int f21\n    int f22\n    int f23\n    int f24\n}\nclass H {\n    saved = none\n    handle {\n        Wait(Big a, Big b, Big d, int c), k => {\n            print(a.f0, b.f24, c)\n            saved = k\n        }\n        Go(), k => {\n            saved()\n            k()\n        }\n    }\n}\njob(int x) {\n    y = x + 1\n    z = y * 2\n    perform Wait(Big(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24), Big(100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124), Big(0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0), z)\n    print("after", x, y, z)\n}\napply (h = H()) {\n    t = start(job, 4)\n    t()\n    perform Go()\n}\n', "operation arguments that need more than 57 words")

    def test_lists_of_kept_continuations(self):
        queue = """class Q {
    ready = []
    handle {
        Wait(), k => { ready.append(k) }
        Go(), k => {
            while ready.len() > 0 { ready.pop(0)() }
            k()
        }
        Drop(), k => {
            ready.pop()
            k()
        }
    }
}
job(int i) {
    print(i)
    perform Wait()
    print(i + 100)
}
"""
        def run(count, tail):
            return queue + "apply (q = Q()) {\n    for i in 1..%d {\n        c = start(job, i)\n        c()\n    }\n%s}\n" % (count, tail)
        self.source(run(3, "    perform Drop()\n    perform Go()\n"))
        self.assertEqual(self.command("run").stdout, b"1\n2\n3\n101\n102\n")
        self.source(run(65, "    perform Go()\n"))
        self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)
        self.source(run(1, "    perform Drop()\n    perform Drop()\n"))
        self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)
        self.source(queue.replace("ready.pop(0)()", "ready.pop(ready.len() - 2)()").replace("while ready.len() > 0", "while ready.len() > 1") +
                    "apply (q = Q()) {\n    for i in 1..4 {\n        c = start(job, i)\n        c()\n    }\n    perform Go()\n}\n")
        self.assertEqual(self.command("run").stdout, b"1\n2\n3\n4\n103\n102\n101\n")
        self.source(queue.replace("ready.pop(0)()", "ready.pop(3)()") + "apply (q = Q()) {\n    c = start(job, 1)\n    c()\n    perform Go()\n}\n")
        self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)
        self.reject("class Box { items = [] }\nprint(1)\n", "an empty list field default needs a declared type")

    def test_named_and_scoped_handler_overrides(self):
        source = """class Real { handle { Get(), k => k(1) } }
class Fake { handle { Get(), k => k(99) } }
class Other { handle { Get(), k => k(7) } }
read() { return perform Get() }
lib() {
    apply parser (src = Real()) { return read() }
}
both() {
    apply nested (src = Real()) {
        apply (alt = Other()) { return read() }
    }
}
print(lib())
apply (parser.src = Fake()) { print(lib()) }
apply (src = Fake()) { print(lib()) }
apply (*.src = Fake()) { print(lib(), both()) }
apply (*.alt = Fake()) { print(lib(), both()) }
test "fake" (src = Fake()) { assert lib() == 99 }
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"1\n99\n1\n99 7\n1 99\n")
        self.assertIn(b"PASS fake", self.command("test").stdout)
        self.reject(source.replace("apply (parser.src", "apply (ghost.src"), "unknown override scope 'ghost'")
        self.reject(source.replace("apply (parser.src", "apply (parser.dst"), "scope 'parser' does not bind 'dst'")
        stateful = "class Count {\n    int n\n    handle { Get(), k => { n += 1; k(n) } }\n}\n" \
                   "lib() { apply parser (c = Count(0)) { return perform Get() } }\n"
        self.reject(stateful + "apply (parser.c = Count(5)) { print(lib()) }", "overriding a handler that has state")
        self.reject(stateful + "apply (*.c = Count(5)) { print(lib()) }", "overriding a handler that has state")
