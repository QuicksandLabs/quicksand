from support import CompilerCase


class OutcomeCase(CompilerCase):
    def outputs(self, samples, targets=("v1", "v3")):
        for target in targets:
            for stdin, expected in samples.items():
                with self.subTest(target=target, stdin=stdin):
                    self.assertEqual(self.command("run", "--target=" + target, stdin=f"{stdin}\n".encode()).stdout,
                                     expected.encode())

    def uncaught(self, stdin, expected):
        for target in ("v1", "v3"):
            with self.subTest(target=target, stdin=stdin):
                result = self.command("run", "--target=" + target, stdin=f"{stdin}\n".encode(), status=1)
                self.assertEqual((result.stdout, result.stderr), (b"", expected.encode()))

    def identical_builds(self):
        binaries = []
        for arguments in (("--no-cache", "-j1"), ("--no-cache", "-j4"), ("-j1",), ("-j4",)):
            self.command("build", *arguments)
            binaries.append((self.work / "main").read_bytes())
        self.assertEqual(len(set(binaries)), 1)




class NativeThreadOutcomes(OutcomeCase):

    worker = """#import <thread>
struct Bad { str text; int n }
struct Halt { str why; int n }
noinline int err(Bad | OutOfMemory) panic(Halt) work(int n) {
    if n == 9 { panic(Halt(f"halt {n}", n)) }
    if n > 0 { return err(Bad(f"value {n}", n)) }
    return 1
}
"""

    def test_join_returns_scalar_payload_success_and_panic(self):
        self.source("""#import <thread>
struct Bad { int code; long at }
struct Halt { int why }
noinline int err(Bad) panic(Halt | IntegerOverflow) work(int n) {
    if n == 1 { return err(Bad(n + 6, (long) n * 1000)) }
    if n == 2 { panic(Halt(n)) }
    return n * 3
}
n = read_int(stdin)
t = thread.start(work, n)
match thread.join(t) {
    ok(v) => print("ok", v)
    err(Bad b) => print("bad", b.code, b.at)
    err(e) => print("other", e)
}
""")
        self.outputs({0: "ok 0\n", 1: "bad 7 1000\n", 2: "other Panicked\n", 3: "ok 9\n"})
        self.identical_builds()

    def test_uncaught_failure_reaches_main_and_the_report(self):
        self.source(self.worker + """int err main() {
    t = thread.start(work, 0)
    print(thread.join(t))
    u = thread.start(work, 4)
    print(thread.join(u))
    return 0
}
""")
        result = self.command("run", status=1)
        self.assertEqual((result.stdout, result.stderr), (b"1\n", b"err at line 6: Bad {text=value 4, n=4}\n"))
        self.identical_builds()

    def test_abandoned_failure_becomes_a_named_secondary_cause(self):
        self.source(self.worker + """struct Mine { int k }
int err panic pair(int a, int b, int c) {
    x = thread.start(work, a)
    y = thread.start(work, b)
    if c > 0 { return err(Mine(c)) }
    return thread.join(x) + thread.join(y)
}
n = read_int(stdin)
print(pair(floordiv(n, 100), floordiv(n, 10) % 10, n % 10))
""")
        def report(stdin, *lines):
            self.uncaught(stdin, "".join(line + "\n" for line in lines))
        self.outputs({0: "2\n"})
        report(300, "err at line 6: Bad {text=value 3, n=3}")
        report(40, "err at line 6: Bad {text=value 4, n=4}")
        report(340, "err at line 6: Bad {text=value 3, n=3}", "secondary err at line 6: Bad {text=value 4, n=4}")
        report(7, "err at line 13: Mine {k=7}")
        report(347, "err at line 13: Mine {k=7}", "secondary err at line 6: Bad {text=value 4, n=4}", "additional cleanup failures")
        report(907, "err at line 13: Mine {k=7}", "secondary err at line 13: Panicked")

    def test_scope_reports_the_first_failure_of_mixed_workers(self):
        self.source(self.worker + """struct Worse { long a; long b; long c }
noinline int err(Worse | Bad) two(int n) {
    if n > 1 { return err(Worse((long) n, 2, 3)) }
    return 2
}
noinline int three(int n) { return n }
void err panic run(int a, int b) {
    thread.scope {
        thread.start(three, 1)
        thread.start(work, a)
        thread.start(two, b)
    }
    print("done", a, b)
}
n = read_int(stdin)
match run(floordiv(n, 10), n % 10) {
    ok(_) => print("ok")
    err(Bad e) => print("bad", e.text, e.n)
    err(Worse w) => print("worse", w.a, w.b, w.c)
    err(e) => print("other", e)
}
""")
        self.outputs({0: "done 0 0\nok\n", 50: "bad value 5 5\n", 5: "worse 5 2 3\n", 55: "bad value 5 5\n",
                      90: "other Panicked\n", 95: "other Panicked\n"})
        self.identical_builds()

    def test_scope_is_joined_on_every_way_out(self):
        self.source(self.worker + """struct Own { int k }
int err panic early(int a, int b, int mode) {
    int total = 0
    thread.scope {
        thread.start(work, a)
        if mode == 1 { return 100 }
        if mode == 2 { return err(Own(mode)) }
        for i in 0..2 {
            thread.start(work, b)
            if mode == 3 && i == 1 { return 300 }
            if mode == 4 && i == 1 { break }
            total += 1
        }
        thread.scope {
            thread.start(work, b)
            total += 10
        }
        total += 100
    }
    return total
}
show(int a, int b, int mode) {
    match early(a, b, mode) {
        ok(v) => print("ok", v)
        err(Bad e) => print("bad", e.text, e.n)
        err(Own o) => print("own", o.k)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
mode = read_int(stdin)
show(0, 0, mode)
show(5, 0, mode)
show(0, 6, mode)
""")
        self.outputs({0: "ok 113\nbad value 5 5\nbad value 6 6\n", 1: "ok 100\nbad value 5 5\nok 100\n",
                      2: "own 2\nown 2\nown 2\n", 3: "ok 300\nbad value 5 5\nbad value 6 6\n",
                      4: "ok 111\nbad value 5 5\nbad value 6 6\n"})

    def test_failures_are_caught_inside_and_outside_an_open_scope(self):
        self.source(self.worker + """struct Own { int k }
noinline int err(Own) check(int k) {
    if k > 0 { return err(Own(k)) }
    return 5
}
int err panic local(int a, int b, int k) {
    int total = 0
    thread.scope {
        thread.start(work, a)
        match check(k) {
            ok(v) => { total += v }
            err(Own o) => { total += o.k * 100 }
        }
        t = thread.start(work, b)
        match thread.join(t) {
            ok(v) => { total += v }
            err(Bad e) => { total += e.n * 1000 }
        }
    }
    return total
}
n = read_int(stdin)
match local(floordiv(n, 100), floordiv(n, 10) % 10, n % 10) {
    ok(v) => print("ok", v)
    err(Bad e) => print("bad", e.text, e.n)
    err(e) => print("err", e)
}
""")
        self.outputs({0: "ok 6\n", 30: "ok 3005\n", 32: "ok 3200\n", 832: "bad value 8 8\n", 90: "err Panicked\n"})

    def test_handle_carries_its_failures_between_functions(self):
        self.source(self.worker + """begin(int n) { return thread.start(work, n) }
noinline finish(t) { return thread.join(t) + 10 }
noinline relay(t, int k) {
    if k == 3 { panic("three") }
    return finish(t)
}
n = read_int(stdin)
t = begin(floordiv(n, 10))
match relay(t, n % 10) {
    ok(v) => print("ok", v)
    err(Bad b) => print("bad", b.text, b.n)
    err(e) => print("err", e)
    panic(p) => print("panic", p)
}
""")
        self.outputs({0: "ok 11\n", 40: "bad value 4 4\n", 3: "panic three\n", 43: "panic three\n", 90: "err Panicked\n"})

    def test_types_must_be_declared_and_panics_end_at_the_join(self):
        source = self.worker + """int err(OutOfMemory | Panicked | Denied%s) panic run(int n) {
    t = thread.start(work, n)
    return thread.join(t)
}
print(run(0))
"""
        self.reject(source % "", "undeclared error type Bad")
        self.output(source % " | Bad", "1\n")
        scoped = self.worker + """void err(OutOfMemory | Panicked | Denied) run(int n) {
    thread.scope { thread.start(work, n) }
}
run(0)
"""
        self.reject(scoped, "undeclared error type Bad")

    def test_simulated_scope_holds_sleeping_workers(self):
        self.source("""#import <thread>
struct Bad { str text }
noinline int err(Bad | OutOfMemory) panic nap(int n) {
    if n == 1 { sleep(3ms) } else { sleep(1ms) }
    if n == 2 { return err(Bad(f"nap {n}")) }
    return n
}
void err panic hold(int second) {
    thread.scope {
        thread.start(nap, 1)
        thread.start(nap, second)
        thread.start(nap, 4)
    }
}
sim "scope" (runs=30, sched=Sim(threads=5)) {
    hold(3)
    assert clock.now() == 3ms
    match hold(2) {
        ok(_) => assert clock.now() == 0ms
        err(Bad b) => assert b.text == "nap 2"
        err(e) => assert str(e) == ""
    }
    assert clock.now() == 6ms
}
""")
        self.assertIn(b"PASS scope (30 cases", self.command("sim").stdout)

    def test_cached_callers_follow_a_worker_whose_payload_changes(self):
        source = """#import <thread>
struct Bad { %s }
noinline int err(Bad) panic work(int n) {
    if n > 5 { return err(Bad(%s)) }
    return n
}
begin(int n) { return thread.start(work, n) }
finish(t) { return thread.join(t) }
t = begin(7)
match finish(t) {
    ok(v) => print(v)
    err(Bad b) => print(b)
    err(e) => print(e)
}
"""
        for fields, values in (("int n", "n"), ("long a; long b; int n", "1, 2, n"), ("int n", "n")):
            with self.subTest(fields=fields):
                self.source((source % (fields, values)).replace("print(b)", "print(b.n)"))
                self.assertEqual(self.command("run").stdout, b"7\n")
                self.command("build")
                cached = (self.work / "main").read_bytes()
                self.command("build", "--no-cache")
                self.assertEqual(cached, (self.work / "main").read_bytes())

    def test_native_diagnostic_entry_is_specialized_to_typed_threads(self):
        source = """#import <thread>
noinline int err work(int n) {
    if n > 5 { return err("large") }
    return n
}
t = thread.start(work, 3)
print(thread.join(t))
"""
        self.source(source)
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_thread_start_words:", listing)
        self.assertIn(b"\nrt_thread_join_words:", listing)
        self.assertNotIn(b"rt_thread_start_native_outcome_words:", listing)
        self.assertNotIn(b"rt_thread_join_native_outcome_words:", listing)
        self.source(source.replace("noinline", "struct Bad { int n }\nnoinline").replace('err("large")', "err(Bad(n))"))
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_thread_start_native_outcome_words:", listing)
        self.assertIn(b"\nrt_thread_join_native_outcome_words:", listing)
        self.assertNotIn(b"\nrt_thread_start:", listing)

    def test_native_failure_catches_preserve_every_pinnable_register(self):
        source = """#import <thread>
struct Small { int code }
struct Bad { int code; str why }
noinline int err(Small) small(int n) {
    if n == 1 { return err(Small(n)) }
    return n
}
noinline int err(Bad | OutOfMemory) work(int n) {
    if n == 1 { return err(Bad(n, f"bad {n}")) }
    return n
}
noinline long err panic test_pins(int n) {
    arg0 long x = 101 + n
    arg4 long y = 102 + n
    arg5 long z = 103 + n
    temp0 long a = 104 + n
    temp1 long b = 105 + n
    rbp long c = 106 + n
    saved0 long d = 107 + n
    saved1 long e = 108 + n
    saved2 long f = 109 + n
    saved3 long g = 110 + n
    saved4 long h = 111 + n
    match small(n) {
        ok(v) => x += v
        err(Small failure) => print(failure.code)
    }
    match work(n) {
        ok(v) => y += v
        err(Bad failure) => print(failure.code, failure.why)
        err(_) => print("memory")
    }
    match work(n) {
        ok(v) => z += v
        err(_) => print("discard")
    }
    t = thread.start(work, n)
    match thread.join(t) {
        ok(v) => a += v
        err(Bad failure) => print(failure.code, failure.why)
        err(_) => print("other")
    }
    print(x,y,z,a,b,c,d,e,f,g,h)
    return x+y+z+a+b+c+d+e+f+g+h
}
print(test_pins(0),test_pins(1),test_pins(2))
"""
        import re
        plain = re.sub(r"^    (?:arg0|arg4|arg5|temp0|temp1|rbp|saved[0-4]) long", "    long", source, flags=re.M)
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.source(plain)
                expected = self.command("run", "--target=" + target).stdout
                self.assertIn(b"1166 1177 1196", expected)
                self.source(source)
                self.assertEqual(self.command("run", "--target=" + target).stdout, expected)

    def test_native_typed_workers_move_owned_text_success_and_destroy_discarded_results(self):
        source = """#import <thread>
#from <sched> import Scheduler
struct Bad { str message; int n }
noinline str err(Bad | OutOfMemory) panic work(int n) {
    if n<0 { return err(Bad(f"bad {n}", n)) }
    if n==8 { panic("stop") }
    return f"good {n}"
}
void err panic tasks(int n) {
    apply(sched=Scheduler(threads=2)) {
        a=spawn work(n)
        match await a {
            ok(v)=>print(v)
            err(Bad b)=>print(b.message, b.n)
            err(e)=>print("other",e)
            panic(p)=>print("panic",p)
        }
        spawn work(100)
    }
}
void err panic threads(int n) {
    a=thread.start(work,n)
    match thread.join(a) {
        ok(v)=>print(v)
        err(Bad b)=>print(b.message,b.n)
        err(e)=>print("other", e)
    }
    thread.scope { thread.start(work, 101) }
}
for n in [-3,4,8] { tasks(n); threads(n) }
"""
        self.source(source)
        self.assertEqual(self.command("run", "--no-cache").stdout,
                         b"bad -3 -3\nbad -3 -3\ngood 4\ngood 4\npanic stop\nother Panicked\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_task_spawn_native_owned_text_outcome_raw:", listing)
        self.assertIn(b"\nrt_thread_join_native_managed_outcome_words:", listing)
        self.assertNotIn(b"\nrt_task_spawn_managed_raw:", listing)
        self.identical_builds()
        self.source(source[:source.index("for n in [-3,4,8]")] + """
test "native managed results" (sched=Sim(threads=3)) {
    for n in [-3,4,8] { tasks(n); threads(n) }
}
""")
        self.assertIn(b"PASS native managed results", self.command("test").stdout)
