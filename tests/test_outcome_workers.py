import re

from test_outcome_text import OutcomeCase


class ThreadOutcomes(OutcomeCase):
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



    def test_payload_outlives_its_worker_and_the_joining_frame(self):
        self.source("""#import <thread>
struct Bad { str text; list(int) seen; long at }
noinline list(int) err(Bad | OutOfMemory) panic work(int n) {
    list(int) xs = [n, n + 1]
    if n % 2 == 1 { return err(Bad(f"odd {n}", xs, (long) n)) }
    xs.append(9)
    return xs
}
list(int) err panic both(int a, int b) {
    x = thread.start(work, a)
    y = thread.start(work, b)
    p = thread.join(x)
    q = thread.join(y)
    p.append(q[0])
    return p
}
show(int a, int b) {
    match both(a, b) {
        ok(v) => print("ok", v)
        err(Bad e) => print(e.text, e.seen, e.at)
        err(e) => print("other", e)
    }
}
n = read_int(stdin)
show(n, 4)
show(n, 5)
""")
        self.outputs({2: "ok [2, 3, 9, 4]\nodd 5 [5, 6] 5\n", 1: "odd 1 [1, 2] 1\nodd 1 [1, 2] 1\n"})
        self.identical_builds()
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_thread_start_native_outcome_words:", listing)
        self.assertIn(b"\nrt_thread_transfer_unique_list:", listing)


    def test_native_list_success_real_and_simulated(self):
        self.source("""#import <thread>
struct Bad { str text; list(int) seen; long at }
noinline list(int) err(Bad | OutOfMemory) panic work(int n) {
    list(int) xs = [n, n + 1]
    if n % 2 == 1 { return err(Bad(f"odd {n}", xs, (long) n)) }
    xs.append(9)
    return xs
}
void err panic check(int n) {
    t=thread.start(work,n)
    match thread.join(t) {
        ok(v)=> { assert n%2==0; assert v == [n,n+1,9] }
        err(Bad e)=> { assert n%2==1; assert e.seen == [n,n+1]; assert e.text == f"odd {n}" }
        err(_)=>assert false
    }
}
test "simulated" (sched=Sim(threads=2)) { check(2); check(1) }
test "real" { check(2); check(1) }
""")
        result = self.command("test")
        self.assertIn(b"PASS simulated", result.stdout)
        self.assertIn(b"PASS real", result.stdout)

    def test_worker_is_also_an_ordinary_function(self):
        self.source("""#import <thread>
struct Big { long a; long b; long c; long d; long e; long f; long g; str text; list(str) names; double z }
struct Small { unsigned char k; short m }
noinline list(str) err(Big | Small | OutOfMemory) panic work(int n, str s) {
    if n == 1 { return err(Big(1, 2, 3, 4, 5, 6, 7, s + "!", [s, "x"], 2.5)) }
    if n == 2 { return err(Small(200, (short) -7)) }
    return [s, s + "?"]
}
noinline int err(Small) panic other(int n) {
    if n > 1 { return err(Small((unsigned char) n, 4)) }
    return n
}
show(result) { print("ok", result) }
n = read_int(stdin)
t = thread.start(work, n, "started", name="named", stack=256KiB)
match thread.join(t) {
    ok(v) => show(v)
    err(Big b) => print("big", b.a + b.g, b.text, b.names, b.z)
    err(Small x) => print("small", x.k, x.m)
    err(e) => print("err", e)
}
match work(n, "called") {
    ok(v) => show(v)
    err(Big b) => print("big", b.a + b.g, b.text, b.names, b.z)
    err(Small x) => print("small", x.k, x.m)
    err(e) => print("err", e)
}
u = thread.start(other, n)
match thread.join(u) {
    ok(v) => show(v)
    err(Small x) => print("other", x.k, x.m)
    err(e) => print("err", e)
}
""")
        self.outputs({0: "ok [started, started?]\nok [called, called?]\nok 0\n",
                      1: "big 8 started! [started, x] 2.5\nbig 8 called! [called, x] 2.5\nok 1\n",
                      2: "small 200 -7\nsmall 200 -7\nother 2 4\n"})
        self.identical_builds()
        listing=self.command("build","--asm","--no-cache").stdout
        for helper in (b"rt_thread_join_native_header_outcome_words",b"rt_move_header_list_except",b"rt_print_header_list"):
            self.assertIn(b"\n"+helper+b":",listing)
        self.assertNotIn(b"\nrt_copy:",listing)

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


    def test_parent_without_room_for_the_payload_runs_out_of_memory(self):
        self.source("""#import <thread>
struct Heavy { str text }
noinline int err(Heavy | OutOfMemory) panic work(int n) { return err(Heavy("0123456789" * n)) }
int err panic tight(int n, int held) heap(12000) {
    t = thread.start(work, n)
    list(long) xs = []
    for i in 1..held { xs.append((long) i) }
    return thread.join(t) + xs.len()
}
show(int n, int held) {
    match tight(n, held) {
        ok(v) => print("ok", v)
        err(Heavy h) => print("heavy", h.text.len())
        err(e) => print("err", e)
    }
}
show(300, 2)
show(300, 1000)
show(300, 2)
show(2000, 2)
""")
        self.outputs({0: "heavy 3000\nerr OutOfMemory\nheavy 3000\nerr OutOfMemory\n"})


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


    def test_real_and_simulated_threads_share_a_program(self):
        source = self.worker + """int err panic pair(int a, int b) {
    x = thread.start(work, a)
    y = thread.start(work, b)
    return thread.join(x) + thread.join(y)
}
void err panic scoped(int a, int b) {
    thread.scope {
        thread.start(work, a)
        thread.start(work, b)
    }
}
str err panic kind(int a, int b) {
    str paired = match pair(a, b) {
        ok(v) => str(v)
        err(Bad e) => e.text
        err(e) => str(e)
        panic(_) => "panic"
    }
    str held = match scoped(a, b) {
        ok(_) => "done"
        err(Bad e) => e.text
        err(e) => str(e)
        panic(_) => "panic"
    }
    return paired + "," + held
}
void err panic cases() {
    assert kind(0, 0) == "2,done"
    assert kind(3, 0) == "value 3,value 3"
    assert kind(3, 4) == "value 3,value 3"
    assert kind(0, 4) == "value 4,value 4"
    assert kind(9, 0) == "Panicked,Panicked"
    assert kind(0, 9) == "Panicked,Panicked"
}
test "simulated" (sched=Sim(threads=2)) { cases() }
test "real" { cases() }
test "uncaught" { print(pair(0, 8)) }
"""
        self.source(source)
        result = self.command("test", status=1)
        self.assertIn(b"PASS simulated", result.stdout)
        self.assertIn(b"PASS real", result.stdout)
        self.assertIn(b"FAIL uncaught", result.stdout)
        self.assertIn(b"err at line 6: Bad {text=value 8, n=8}", result.stderr)

        self.source(source.split("void err panic cases()")[0] + """
n=read_int(stdin)
print(kind(n,0))
""")
        self.outputs({0:"2,done\n", 3:"value 3,value 3\n", 9:"Panicked,Panicked\n"})
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_catch_native_static_header:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()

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



    def test_untyped_workers_do_not_link_the_typed_entry_points(self):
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
        self.assertNotIn(b"rt_thread_start_native_outcome", listing)
        self.assertNotIn(b"rt_thread_join_native_outcome", listing)
        self.source(source.replace("noinline", "struct Bad { int n }\nnoinline").replace('err("large")', "err(Bad(n))"))
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_thread_start_native_outcome_words:", listing)
        self.assertIn(b"\nrt_thread_join_native_outcome_words:", listing)
        self.assertNotIn(b"\nrt_thread_start:", listing)

    def test_scalar_tasks_with_typed_failures_travel_in_packed_words(self):
        source = """#from <sched> import Scheduler
struct Bad { int code; str why }
struct Halt { int at }
noinline work(int n, long scale) {
    if n == 3 { return err(Bad(n, f"three {scale * n}")) }
    if n == 7 { panic(Halt(n)) }
    return scale + n
}
noinline half(double x) {
    if x > 8.0 { return err(Bad(9, "large")) }
    return x / 2.0
}
noinline halt(int n) {
    if n == 1 { panic(Halt(n)) }
    return n > 0
}
%s
run(int n) {
    apply (sched=Scheduler(threads=%d)) {
        a = spawn work(n, 5000000000)
        b = spawn work(n + 1, -9)
        c = spawn half((double) n)
        d = spawn halt(n)
        x = await a
        y = await b
        return f"{x} {y} {await c} {await d}"
    }
}
for n in 0..9 {
    match run(n) {
        ok(v) => print(v)
        err(Bad b) => print("bad", b.code, b.why)
        panic(Halt h) => print("halt", h.at)
        err(e) => print(e)
        panic(p) => print(p)
    }
}
"""
        output = b"""5000000000 -8 0.0 false
halt 1
bad 3 three -27
bad 3 three 15000000000
5000000004 -4 2.0 true
5000000005 -3 2.5 true
halt 7
halt 7
5000000008 0 4.0 true
bad 9 large
"""
        for workers in (1, 3):
            with self.subTest(workers=workers):
                self.source(source % ("", workers))
                self.assertEqual(self.command("run").stdout, output)
                listing = self.command("build", "--asm").stdout
                self.assertIn(b"\nrt_task_spawn_native_outcome_raw:", listing)
                self.assertIn(b"\nrt_task_await_native_outcome_raw:", listing)
                self.assertNotIn(b"\nrt_task_spawn_outcomes:", listing)
                self.assertNotIn(b"\nrt_task_await_outcome:", listing)
        # Text does not fit a word, and its task shares the scheduler.
        self.source(source.replace("await d}", "await d} {await t}").replace("        x = await a\n", """        t = spawn label(n)
        x = await a
""") % ("""noinline label(int n) {
    if n == 5 { return err(Bad(n, "label")) }
    return f"<{n}>"
}""", 3))
        lines = [line + b" <%d>" % n if b"." in line else line for n, line in enumerate(output.split(b"\n"))]
        self.assertEqual(self.command("run").stdout, b"\n".join(lines).replace(b"5000000005 -3 2.5 true <5>", b"bad 5 label"))
        listing = self.command("build", "--asm").stdout
        for name in (b"spawn_native_owned_text_outcome_raw", b"spawn_native_outcome_raw", b"await_native_outcome_raw"):
            self.assertIn(b"\nrt_task_%s:" % name, listing)
        self.assertNotIn(b"\nrt_task_spawn_outcomes:", listing)
        self.assertNotIn(b"\nrt_task_await_outcome:", listing)
        # Only a failure that owns text needs room for text, and a heap to carry it to another worker.
        self.source("""#from <sched> import Scheduler
struct Flat { int code; long at }
struct Text { int code; str why }
noinline flat(int n) {
    if n == 1 { return err(Flat(n, 7)) }
    if n == 2 { return err("static") }
    return n
}
noinline owned(int n) {
    if n == 1 { return err(Text(n, f"text {n}")) }
    return n
}
noinline mixed(int n) {
    if n == 1 { return err(Flat(n, 8)) }
    if n == 2 { return err(f"reason {n}") }
    return n
}
apply (sched=Scheduler(threads=3)) {
    for n in 0..2 {
        a = spawn flat(n)
        b = spawn owned(n)
        c = spawn mixed(n)
        match await a {
            ok(v) => print(v)
            err(Flat f) => print("flat", f.code, f.at)
            err(e) => print(e)
        }
        match await b {
            ok(v) => print(v)
            err(Text x) => print("text", x.code, x.why)
            err(e) => print(e)
        }
        match await c {
            ok(v) => print(v)
            err(Flat f) => print("flat", f.code, f.at)
            err(e) => print(e)
        }
    }
}
""")
        self.assertEqual(self.command("run").stdout,
                         b"0\n0\n0\nflat 1 7\ntext 1 text 1\nflat 1 8\nstatic\n2\nreason 2\n")
        listing = self.command("build", "--asm").stdout
        # Every worker uses one word for its argument, one for its
        # success result, and its own typed diagnostic layout descriptor.
        self.assertEqual(re.findall(rb"mov r8d, (0x[0-9a-f]+)\n[^\n]*lea r9, [^\n]+\n[^\n]*call [^\n]*<rt_task_spawn_native_outcome_raw>", listing),
                         [b"0xc0010001"] * 3)
        self.assertNotIn(b"\nrt_task_spawn_outcomes:", listing)
        # A function that ends in a tail call keeps its handles in full slots.
        self.source("""#from <sched> import Scheduler
struct Bad { int code; str why }
noinline work(int n, long scale) {
    if n == 3 { return err(Bad(n, f"three {scale * n}")) }
    return scale + n
}
noinline last(long total, str text) {
    if total > 13 { return err(Bad((int) total, text)) }
    return total
}
noinline sum(int n) {
    total = (long) 0
    apply (sched=Scheduler(threads=2)) {
        a = spawn work(n, 1)
        b = spawn work(n + 1, 2)
        total += await a + await b
    }
    become last(total, f"after {n}")
}
for n in 0..6 {
    match sum(n) {
        ok(v) => print(v)
        err(Bad b) => print("bad", b.code, b.why)
        err(e) => print(e)
        panic(p) => print(p)
    }
}
""")
        self.assertEqual(self.command("run").stdout,
                         b"4\n6\nbad 3 three 6\nbad 3 three 3\n12\nbad 14 after 5\nbad 16 after 6\n")
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_task_spawn_native_outcome_raw:", listing)
        self.assertIn(b"\nrt_native_text_outcome_tail_begin:", listing)
        self.assertNotIn(b"\nrt_tail_leave:", listing)
        self.identical_builds()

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


class TaskOutcomes(OutcomeCase):
    worker = ThreadOutcomes.worker.replace("#import <thread>", "#from <sched> import Scheduler")

    def test_await_returns_scalar_payload_success_and_panic(self):
        self.source("""#from <sched> import Scheduler
struct Bad { int code; long at }
struct Halt { int why }
noinline int err(Bad) panic(Halt | IntegerOverflow) work(int n) {
    if n == 1 { return err(Bad(n + 6, (long) n * 1000)) }
    if n == 2 { panic(Halt(n + 40)) }
    return n * 3
}
show(int n, int threads) {
    apply (sched=Scheduler(threads=threads)) {
        t = spawn work(n)
        match await t {
            ok(v) => print("ok", v)
            err(Bad b) => print("bad", b.code, b.at)
            err(e) => print("other", e)
            panic(Halt h) => print("halt", h.why)
            panic(p) => print("stop", p)
        }
    }
}
n = read_int(stdin)
show(n, 1)
show(n, 3)
""")
        self.outputs({0: "ok 0\n" * 2, 1: "bad 7 1000\n" * 2, 2: "halt 42\n" * 2, 3: "ok 9\n" * 2,
                      1000000000: "stop IntegerOverflow\n" * 2})
        self.identical_builds()



    def test_payload_outlives_its_task_and_scheduler(self):
        self.source("""#from <sched> import Scheduler
struct Bad { str text; list(int) seen; long at }
noinline list(int) err(Bad | OutOfMemory) panic work(int n) {
    list(int) xs = [n, n + 1]
    if n % 2 == 1 { return err(Bad(f"odd {n}", xs, (long) n)) }
    xs.append(9)
    return xs
}
list(int) err panic both(int a, int b) {
    apply (sched=Scheduler(threads=2)) {
        x = spawn work(a)
        y = spawn work(b)
        q = await y
        p = await x
        p.append(q[0])
        return p
    }
}
show(int a, int b) {
    match both(a, b) {
        ok(v) => print("ok", v)
        err(Bad e) => print(e.text, e.seen, e.at)
        err(e) => print("other", e)
        panic(p) => print("panic", p)
    }
}
n = read_int(stdin)
show(n, 4)
show(n, 5)
""")
        self.outputs({2: "ok [2, 3, 9, 4]\nodd 5 [5, 6] 5\n", 1: "odd 1 [1, 2] 1\nodd 5 [5, 6] 5\n"})
        self.identical_builds()
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_task_spawn_native_owned_list_outcome_raw:", listing)
        self.assertIn(b"\nrt_thread_transfer_unique_list:", listing)


    def test_native_list_success_real_and_simulated(self):
        self.source("""#from <sched> import Scheduler
struct Bad { str text; list(int) seen; long at }
noinline list(int) err(Bad | OutOfMemory) panic work(int n) {
    list(int) xs = [n, n + 1]
    if n % 2 == 1 { return err(Bad(f"odd {n}", xs, (long) n)) }
    xs.append(9)
    return xs
}
void err panic check(int n) {
    t=spawn work(n)
    match await t {
        ok(v)=> { assert n%2==0; assert v == [n,n+1,9] }
        err(Bad e)=> { assert n%2==1; assert e.seen == [n,n+1]; assert e.text == f"odd {n}" }
        err(_)=>assert false
        panic(_)=>assert false
    }
}
test "simulated" (sched=Sim(threads=2)) { check(2); check(1) }
test "real" (sched=Scheduler(threads=2)) { check(2); check(1) }
""")
        result = self.command("test")
        self.assertIn(b"PASS simulated", result.stdout)
        self.assertIn(b"PASS real", result.stdout)

    def test_native_header_success_moves_and_discards_in_both_schedulers(self):
        self.source("""#from <sched> import Scheduler
struct Bad { str why }
noinline list(str) err(Bad | OutOfMemory) panic work(int n) {
    if n==1 { err(Bad(f"bad {n}")) }
    return [f"x{n}", "literal", f"y{n}"]
}
void err panic check(int n) {
    t=spawn work(n)
    match await t {
        ok(v)=> {
            assert v.len()==3
            assert v[0]=="x2"
            assert v[1]=="literal"
            assert v[2]=="y2"
        }
        err(Bad b)=>assert b.why=="bad 1"
        err(_)=>assert false
        panic(_)=>assert false
    }
}
test "simulated" (sched=Sim(threads=2)) { check(2); check(1); spawn work(2) }
test "real" (sched=Scheduler(threads=2)) { check(2); check(1); spawn work(2) }
""")
        result=self.command("test")
        self.assertIn(b"PASS simulated",result.stdout)
        self.assertIn(b"PASS real",result.stdout)

    def test_later_handles_stay_usable_after_a_caught_failure(self):
        self.source(self.worker + """struct Wide { long a; long b; long c; long d; list(str) names; double z }
noinline str err(Wide | Bad | OutOfMemory) panic other(int n) {
    if n == 1 { return err(Wide(1, 2, 3, 4, ["w", f"{n}"], 2.5)) }
    if n == 2 { return err(Bad("from other", n)) }
    return f"text {n}"
}
noinline int bare(int n) { return n }
n = read_int(stdin)
apply (sched=Scheduler(threads=3)) {
    x = spawn work(n)
    y = spawn other(n)
    z = spawn bare(n)
    match await y {
        ok(v) => print("ok", v)
        err(Wide w) => print("wide", w.a + w.d, w.names, w.z)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
    match await x {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.text, b.n)
        err(e) => print("err", e)
        panic(Halt h) => print("halt", h.why, h.n)
        panic(p) => print("panic", p)
    }
    print(await z)
}
""")
        self.outputs({0: "ok text 0\nok 1\n0\n", 1: "wide 5 [w, 1] 2.5\nbad value 1 1\n1\n",
                      2: "err Bad(text=from other, n=2)\nbad value 2 2\n2\n", 9: "ok text 9\nhalt halt 9 9\n9\n"})


    def test_uncaught_failure_reaches_main_and_the_report(self):
        self.source(self.worker + """int err panic main() {
    apply (sched=Scheduler(threads=2)) {
        t = spawn work(0)
        print(await t)
        u = spawn work(4)
        print(await u)
    }
    return 0
}
""")
        result = self.command("run", status=1)
        self.assertEqual((result.stdout, result.stderr), (b"1\n", b"err at line 6: Bad {text=value 4, n=4}\n"))
        self.identical_builds()


    def test_scheduler_end_reports_abandoned_failures_in_spawn_order(self):
        self.source(self.worker + """struct Mine { int k }
int err panic pair(int a, int b, int c) {
    apply (sched=Scheduler(threads=2)) {
        spawn work(a)
        spawn work(b)
        if c > 0 { return err(Mine(c)) }
    }
    return 5
}
n = read_int(stdin)
print(pair(floordiv(n, 100), floordiv(n, 10) % 10, n % 10))
""")
        def report(stdin, *lines):
            self.uncaught(stdin, "".join(line + "\n" for line in lines))
        halt = "panic at line 5: Halt {why=halt 9, n=9}"
        self.outputs({0: "5\n"})
        report(300, "err at line 6: Bad {text=value 3, n=3}")
        report(40, "err at line 6: Bad {text=value 4, n=4}")
        report(340, "err at line 6: Bad {text=value 3, n=3}", "secondary err at line 6: Bad {text=value 4, n=4}")
        report(900, halt)
        report(940, halt, "secondary err at line 6: Bad {text=value 4, n=4}")
        report(490, halt, "secondary err at line 6: Bad {text=value 4, n=4}")
        report(990, halt, "secondary panic at line 5: Halt {why=halt 9, n=9}")
        report(7, "err at line 14: Mine {k=7}")
        report(47, "err at line 14: Mine {k=7}", "secondary err at line 6: Bad {text=value 4, n=4}")
        report(347, "err at line 14: Mine {k=7}", "secondary err at line 6: Bad {text=value 3, n=3}", "additional cleanup failures")
        report(97, halt, "secondary err at line 14: Mine {k=7}")
        report(397, halt, "secondary err at line 14: Mine {k=7}", "additional cleanup failures")
        self.identical_builds()


    def test_repeated_worker_result_reads_borrow_the_same_live_owner(self):
        source = """#from <sched> import Scheduler
struct Bad { str why }
noinline str err(Bad | OutOfMemory) work(int n) {
    if n<0 { err(Bad(f"bad {n}")) }
    return f"x{n}"
}
n=read_int(stdin)
apply(sched=Scheduler(threads=2)) {
    t=spawn work(n)
    match await t {
        ok(v) => {
            for i in 0..2 {
                label=v
                print(label,i)
            }
            print(v, v.len())
        }
        err(Bad b) => print(b.why)
        err(e) => print(e)
    }
}
"""
        for code, extra in ((source, "x7 2\n"), (source.replace("            print(v, v.len())\n", ""), "")):
            self.source(code)
            self.outputs({7: "x7 0\nx7 1\nx7 2\n" + extra, -1: "bad -1\n"})
            self.assertIn(b"borrow whole-text header, statically bounded lifetime", self.command("lower").stdout)
            listing = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(b"\nrt_task_spawn_native_owned_text_outcome_raw:", listing)
            self.assertNotIn(b"\nrt_copy_whole_text:", listing)
            self.assertNotIn(b"\nrt_copy:", listing)
            self.identical_builds()

    def test_task_reports_the_failures_of_tasks_it_left_behind(self):
        self.source(self.worker + """struct Mine { int k }
noinline int err panic parent(int own, int child) {
    spawn work(child)
    if own > 8 { panic("own") }
    if own > 0 { return err(Mine(own)) }
    return 2
}
int err panic run(int own, int child, int threads) {
    apply (sched=Scheduler(threads=threads)) {
        t = spawn parent(own, child)
        return await t
    }
}
show(int own, int child, int threads) {
    match run(own, child, threads) {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.text, b.n)
        err(Mine m) => print("mine", m.k)
        err(e) => print("err", e)
        panic(Halt h) => print("halt", h.why)
        panic(p) => print("panic", p)
    }
}
n = read_int(stdin)
show(floordiv(n, 10), n % 10, 1)
show(floordiv(n, 10), n % 10, 3)
""")
        self.outputs({0: "ok 2\n" * 2, 4: "bad value 4 4\n" * 2, 9: "halt halt 9\n" * 2, 30: "mine 3\n" * 2,
                      34: "mine 3\n" * 2, 39: "halt halt 9\n" * 2, 90: "panic own\n" * 2, 94: "panic own\n" * 2,
                      99: "panic own\n" * 2})
        self.identical_builds()

    def test_scheduler_ends_on_every_way_out(self):
        self.source(self.worker + """struct Own { int k }
int err panic early(int a, int b, int mode) {
    int total = 0
    apply (sched=Scheduler(threads=2)) {
        spawn work(a)
        if mode == 1 { return 100 }
        if mode == 2 { return err(Own(mode)) }
        for i in 0..2 {
            spawn work(b)
            if mode == 3 && i == 1 { return 300 }
            if mode == 4 && i == 1 { break }
            total += 1
        }
        apply (sched=Scheduler(threads=1)) {
            spawn work(b)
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
        panic(Halt h) => print("halt", h.n)
        panic(p) => print("panic", p)
    }
}
mode = read_int(stdin)
show(0, 0, mode)
show(5, 0, mode)
show(0, 6, mode)
show(5, 9, mode)
""")
        self.outputs({0: "ok 113\nbad value 5 5\nbad value 6 6\nhalt 9\n", 1: "ok 100\nbad value 5 5\nok 100\nbad value 5 5\n",
                      2: "own 2\nown 2\nown 2\nown 2\n", 3: "ok 300\nbad value 5 5\nbad value 6 6\nhalt 9\n",
                      4: "ok 111\nbad value 5 5\nbad value 6 6\nhalt 9\n"})

    def test_failures_are_caught_inside_and_outside_an_open_scheduler(self):
        self.source(self.worker + """struct Own { int k }
noinline int err(Own) check(int k) {
    if k > 0 { return err(Own(k)) }
    return 5
}
int err panic local(int a, int b, int k) {
    int total = 0
    apply (sched=Scheduler(threads=2)) {
        spawn work(a)
        match check(k) {
            ok(v) => { total += v }
            err(Own o) => { total += o.k * 100 }
        }
        t = spawn work(b)
        match await t {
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
    panic(Halt h) => print("halt", h.why)
    panic(p) => print("panic", p)
}
""")
        self.outputs({0: "ok 6\n", 30: "ok 3005\n", 32: "ok 3200\n", 832: "bad value 8 8\n", 90: "halt halt 9\n",
                      890: "halt halt 9\n", 930: "halt halt 9\n"})

    def test_recursive_tasks_carry_and_drop_failures(self):
        self.source("""#from <sched> import Scheduler
struct Bad { str text; int n }
noinline int err panic fib(int n, int unlucky) {
    if n == unlucky { return err(Bad(f"unlucky {n}", n)) }
    if n < 2 { return n }
    a = spawn fib(n - 1, unlucky)
    b = spawn fib(n - 2, unlucky)
    return await a + await b
}
show(int n, int unlucky, int threads) {
    apply (sched=Scheduler(threads=threads)) {
        t = spawn fib(n, unlucky)
        match await t {
            ok(v) => print("ok", v)
            err(Bad b) => print("bad", b.text, b.n)
            err(e) => print("err", e)
            panic(p) => print("panic", p)
        }
    }
}
unlucky = read_int(stdin)
show(9, unlucky, 1)
show(9, unlucky, 3)
""")
        self.outputs({20: "ok 34\n" * 2, 9: "bad unlucky 9 9\n" * 2, 1: "bad unlucky 1 1\n" * 2})

    def test_generic_and_lambda_tasks_carry_their_own_types(self):
        self.output("""#from <sched> import Scheduler
generic T
struct Bad { T value; str text }
generic T
noinline T err pick(T value, int n) {
    if n > 2 { return err(Bad(value, "generic")) }
    return value
}
struct Over { int by }
apply (sched=Scheduler(threads=2)) {
    int base = 7
    work = (int n) {
        if n > base { return err(Over(n - base)) }
        return n
    }
    a = spawn pick(4, 1)
    b = spawn pick(2.5, 3)
    c = spawn pick((long) 77, 9)
    d = spawn work(12)
    print(await a)
    match await b {
        ok(v) => print(v)
        err(Bad(double) e) => print("bad", e.value, e.text)
        err(e) => print(e)
    }
    match await c {
        ok(v) => print(v)
        err(Bad(long) e) => print("bad", e.value, e.text)
        err(e) => print(e)
    }
    match await d {
        ok(v) => print(v)
        err(Over e) => print("over", e.by)
        err(e) => print(e)
    }
}
""", "4\nbad 2.5 generic\nbad 77 generic\nover 5\n")

    def test_optional_results_and_tail_calls_end_in_the_task(self):
        self.source("""#from <sched> import Scheduler
struct Bad { int code; str text }
noinline int? err work(int n) {
    if n == 1 { return none }
    if n == 2 { return err(Bad(n, "two")) }
    return n
}
int err panic odd(int n) {
    if n == 0 { return err(Bad(n, "ran out")) }
    become even(n - 1)
}
int err panic even(int n) {
    if n == 0 { return 7 }
    become odd(n - 1)
}
n = read_int(stdin)
apply (sched=Scheduler(threads=2)) {
    a = spawn work(n)
    b = spawn even(100000 + n)
    match await a {
        ok(v) => print("ok", v)
        none => print("none")
        err(Bad x) => print("bad", x.code, x.text)
        err(e) => print("err", e)
    }
    match await b {
        ok(v) => print("ok", v)
        err(Bad x) => print("bad", x.code, x.text)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
""")
        self.outputs({0: "ok 0\nok 7\n", 1: "none\nbad 0 ran out\n", 2: "bad 2 two\nok 7\n"})


    def test_limits_reach_the_task_and_its_payload(self):
        self.output("""#from <sched> import Scheduler
struct Heavy { str text; list(int) seen }
struct Slow { int total; str text }
noinline int err work(int n) {
    list(int) xs = []
    for i in 1..n { xs.append(i) }
    if n > 0 { return err(Heavy("0123456789" * n, xs)) }
    return n
}
noinline int err tight(int n) heap(60000) {
    apply (sched=Scheduler()) {
        t = spawn work(n)
        return await t
    }
}
noinline int err panic count(int n) {
    int total = 0
    for i in 1..n { total += i % 7 }
    return err(Slow(total, "finished"))
}
noinline int err panic paid(int n, int credit) {
    apply (budget=Fuel(credit)) {
        apply (sched=Scheduler(threads=2)) {
            t = spawn count(n)
            return await t
        }
    }
}
show(int n) {
    match tight(n) {
        ok(v) => print("ok", v)
        err(Heavy h) => print("heavy", h.text.len(), h.seen.len())
        err(e) => print("err", e)
    }
}
charge(int n, int credit) {
    match paid(n, credit) {
        ok(v) => print("ok", v)
        err(Slow s) => print("slow", s.total, s.text)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
show(0)
show(10)
show(100000)
show(20)
charge(5, 100000)
charge(5000, 100)
""", "ok 0\nheavy 100 10\nerr OutOfMemory\nheavy 200 20\nslow 15 finished\nerr OverBudget\n")


    def test_threads_and_schedulers_nest(self):
        self.source(self.worker.replace("#from", "#import <thread>\n#from", 1) + """noinline int err panic tasks(int n) {
    apply (sched=Scheduler(threads=2)) {
        t = spawn work(n)
        return await t + 1
    }
}
noinline int err panic threads(int n) {
    t = thread.start(work, n)
    return thread.join(t) + 2
}
n = read_int(stdin)
t = thread.start(tasks, n)
match thread.join(t) {
    ok(v) => print("ok", v)
    err(Bad b) => print("bad", b.text)
    err(e) => print("err", e)
}
apply (sched=Scheduler(threads=2)) {
    u = spawn threads(n)
    match await u {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.text)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
""")
        self.outputs({0: "ok 2\nok 3\n", 5: "bad value 5\n" * 2, 9: "err Panicked\n" * 2})

    def test_types_must_be_declared_at_awaits_and_scheduler_ends(self):
        awaited = self.worker + """int err(OutOfMemory | Denied%s) panic%s run(int n) {
    apply (sched=Scheduler()) {
        t = spawn work(n)
        return await t
    }
}
print(run(0))
"""
        self.output(awaited % (" | Bad", "(Halt)"), "1\n")
        self.reject(awaited % ("", "(Halt)"), "undeclared error type Bad")
        self.reject(awaited % (" | Bad", "(StackOverflow)"), "undeclared panic type Halt")
        dropped = self.worker + """void err(OutOfMemory | Denied%s) panic%s run(int n) {
    apply (sched=Scheduler()) { spawn work(n) }
}
run(0)
"""
        self.output(dropped % (" | Bad", "(Halt)"), "")
        self.reject(dropped % ("", "(Halt)"), "undeclared error type Bad")
        self.reject(dropped % (" | Bad", "(StackOverflow)"), "undeclared panic type Halt")
        self.reject(self.worker + """int run(int n) {
    apply (sched=Scheduler()) {
        t = spawn work(n)
        match await t {
            ok(v) => return v
            err(_) => return 0
        }
    }
}
print(run(0))
""", "add 'panic' to its result or handle it")



    def test_nested_immortal_header_packets_across_task_scopes(self):
        self.source("""#from <sched> import Scheduler
struct Bad { int length; str why }
noinline int err(Bad) parse(str line) {
    if line == "deny" { err(Bad(line.len(), "denied")) }
    return line.len()
}
int err panic total(list(str) lines) {
    int sum=0
    for line in lines {
        t=spawn parse(line)
        match await t {
            ok(n)=>sum+=n
            err(Bad b)=>{ assert b.why=="denied";sum+=b.length }
        }
    }
    return sum
}
void err panic cases() {
    int sum=0
    for lines in [["a","bb"],["deny","ccc"]] { sum+=total(lines) }
    assert sum==10
}
test "real" (sched=Scheduler(threads=2)) { cases() }
test "simulated" (sched=Sim(threads=2)) { cases() }
""")
        result=self.command("test","--no-cache")
        self.assertIn(b"PASS real",result.stdout)
        self.assertIn(b"PASS simulated",result.stdout)

    def test_real_and_simulated_tests_agree(self):
        self.source(self.worker + """int err panic pair(int a, int b) {
    x = spawn work(a)
    y = spawn work(b)
    return await x + await y
}
str err panic kind(int a, int b) {
    t = spawn pair(a, b)
    return match await t {
        ok(v) => str(v)
        err(Bad e) => e.text
        err(e) => str(e)
        panic(Halt h) => h.why
        panic(p) => str(p)
    }
}
void err panic cases() {
    assert kind(0, 0) == "2"
    assert kind(3, 0) == "value 3"
    assert kind(3, 4) == "value 3"
    assert kind(0, 4) == "value 4"
    assert kind(9, 0) == "halt 9"
    assert kind(0, 9) == "halt 9"
    assert kind(3, 9) == "halt 9"
}
test "simulated" (sched=Sim(threads=2)) { cases() }
test "real" (sched=Scheduler(threads=2)) { cases() }
test "awaited" (sched=Scheduler(threads=2)) { assert await spawn work(4) == 1 }
test "dropped" (sched=Scheduler(threads=2)) {
    spawn work(9)
    assert true
}
test "simulated drop" (sched=Sim(threads=2)) {
    spawn work(9)
    return err("own")
}
""")
        result = self.command("test", status=1)
        for line in (b"PASS simulated", b"PASS real\n", b"FAIL awaited\n", b"FAIL dropped\n", b"FAIL simulated drop"):
            self.assertIn(line, result.stdout)
        self.assertIn(b"err at line 6: Bad {text=value 4, n=4}\n", result.stderr)
        self.assertEqual(result.stderr.count(b"panic at line 5: Halt {why=halt 9, n=9}\n"), 2)
        self.assertIn(b"secondary err at line 42: own\n", result.stderr)

    def test_coverage_names_the_failures_of_awaits_joins_and_scheduler_ends(self):
        self.source(self.worker.replace("#from <sched> import Scheduler", "#import <thread>") + """noinline int err panic both(int n) {
    apply (sched=Scheduler(threads=2)) {
        t = spawn work(n)
        spawn work(0)
        return await t
    }
}
noinline int err joined(int n) {
    t = thread.start(work, n)
    return thread.join(t)
}
test "all" {
    int seen = 0
    for n in [0, 1, 9] {
        match both(n) {
            ok(v) => seen += v
            err(_) => seen += 10
            panic(_) => seen += 100
        }
        match joined(n) {
            ok(v) => seen += v
            err(_) => seen += 1000
        }
    }
    assert seen == 2112
}
""")
        report = self.command("cover").stdout.decode()
        for line in ("main.q:13:16 both(int) check err.Bad 1 exercised", "main.q:13:16 both(int) check panic.Halt 1 exercised",
                     "main.q:13:9 both(int) check err.Bad 0 unexplored", "main.q:13:9 both(int) check panic.Halt 0 unexplored",
                     "main.q:18:19 joined(int) check err.Bad 1 exercised",
                     "main.q:18:19 joined(int) check err.Panicked 1 exercised"):
            self.assertIn(line, report)
        self.assertNotIn("joined(int) check panic", report)


    def test_untyped_tasks_do_not_link_the_typed_entry_points(self):
        source = """#from <sched> import Scheduler
noinline str err work(int n) {
    if n > 5 { return err("large") }
    return f"small {n}"
}
apply (sched=Scheduler()) { print(await spawn work(3)) }
"""
        self.source(source)
        listing = self.command("build", "--asm").stdout
        labels = b"\n".join(line for line in listing.splitlines() if line.endswith(b":"))
        self.assertNotIn(b"outcome", labels)
        self.assertNotIn(b"rt_typed_launch:", labels)
        self.source(source.replace("noinline", "struct Bad { int n }\nnoinline").replace('err("large")', "err(Bad(n))"))
        # Static runtime helpers may be inlined by the host C compiler, so
        # look for the exported typed launch entry rather than their names.
        self.assertIn(b"rt_typed_launch:", b"\n".join(line for line in self.command("build", "--asm").stdout.splitlines()
                                                      if line.endswith(b":")))

    def test_cached_callers_follow_a_task_whose_payload_changes(self):
        source = """#from <sched> import Scheduler
struct Bad { %s }
noinline int err(Bad) work(int n) {
    if n > 5 { return err(Bad(%s)) }
    return n
}
noinline int err panic relay(int n) {
    apply (sched=Scheduler()) {
        t = spawn work(n)
        return await t
    }
}
match relay(7) {
    ok(v) => print(v)
    err(Bad b) => print(b.n)
    err(e) => print(e)
    panic(p) => print(p)
}
"""
        for fields, values in (("int n", "n"), ("long a; long b; int n", "1, 2, n"), ("int n", "n")):
            with self.subTest(fields=fields):
                self.source(source % (fields, values))
                self.assertEqual(self.command("run").stdout, b"7\n")
                self.command("build")
                cached = (self.work / "main").read_bytes()
                self.command("build", "--no-cache")
                self.assertEqual(cached, (self.work / "main").read_bytes())
