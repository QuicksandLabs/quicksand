import test_native_thread_outcomes as thread_cases


class NativeTaskOutcomes(thread_cases.OutcomeCase):
    worker = thread_cases.NativeThreadOutcomes.worker.replace("#import <thread>", "#from <sched> import Scheduler")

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

    def test_native_worker_text_result_formats_through_scheduler_return(self):
        self.source("""#from <sched> import Scheduler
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
noinline label(int n) {
    if n == 5 { return err(Bad(n, "label")) }
    return f"<{n}>"
}
run(int n) {
    apply (sched=Scheduler(threads=3)) {
        a = spawn work(n, 5000000000)
        b = spawn work(n + 1, -9)
        c = spawn half((double) n)
        d = spawn halt(n)
        t = spawn label(n)
        x = await a
        y = await b
        return f"{x} {y} {await c} {await d} {await t}"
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
""")
        expected = b"5000000000 -8 0.0 false <0>\nhalt 1\nbad 3 three -27\nbad 3 three 15000000000\n5000000004 -4 2.0 true <4>\nbad 5 label\nhalt 7\nhalt 7\n5000000008 0 4.0 true <8>\nbad 9 large\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.identical_builds()
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"rt_task_spawn_native_outcome_raw", b"rt_task_spawn_native_owned_text_outcome_raw",
                       b"rt_task_await_native_outcome_raw", b"rt_unique_format_native_parts", b"rt_move_unique_whole_text"):
            self.assertIn(b"\n" + helper + b":", listing)
        for helper in (b"rt_task_spawn_managed_raw", b"rt_move_whole_text", b"rt_copy", b"rt_retain"):
            self.assertNotIn(b"\n" + helper + b":", listing)
