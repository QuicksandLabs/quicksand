import json
import re

from support import CompilerCase


LOST = """atomic int value
update() {
    v = value.load()
    value.store(v+1)
    return v
}
sim "tasks" (runs=60,sched=Sim(threads=4, interleave=atomics)) {
    assert thread.available() == 4
    a = spawn update()
    b = spawn update()
    x = await a
    y = await b
    assert value.load() == x + y + 1
    if value.load()==1 { event "lost" }
    if value.load()==2 { event "serialized" }
}
"""


class SimScheduler(CompilerCase):
    def report(self, *args, status=0):
        result = self.command("sim", "--check-determinism", "--format=json", *args, status=status)
        data = json.loads(result.stdout)
        self.assertEqual(data["suite"], "sim")
        return data, result

    def test_choice_between_atomic_load_and_store_finds_lost_update(self):
        self.source(LOST)
        data, result = self.report("--seed=1")
        self.assertEqual(data["cases"], 60)
        self.assertIn(b"event lost:", result.stderr)
        self.assertIn(b"event serialized:", result.stderr)
        lost = int(re.search(rb"event lost: (\d+)", result.stderr)[1])
        clean = int(re.search(rb"event serialized: (\d+)", result.stderr)[1])
        self.assertGreater(lost, 0)
        self.assertGreater(clean, 0)
        self.assertEqual(lost + clean, 60)
        entry, = data["search"]
        self.assertEqual(entry["simulation"]["threads"], 4)
        self.assertEqual(entry["simulation"]["interleave"], "atomics")
        self.assertFalse(entry["simulation"]["weak_memory"])
        detail = entry["determinism"]
        for key in ("scheduling", "control", "outcome", "events"):
            self.assertEqual(detail[key]["status"], "matched")
            self.assertEqual(detail[key]["comparisons"], detail[key]["matches"])
        self.assertEqual(detail["outcome"]["matches"], 60)
        self.assertEqual(detail["events"]["matches"], 60)
        for key in ("outputs", "lifecycles", "random", "clock"):
            self.assertEqual(detail[key]["status"], "unmeasured")
        self.assertEqual(data, self.report("--seed=1")[0])

    def test_scheduler_only_interleaves_at_enabled_boundaries(self):
        self.source(LOST)
        data, result = self.report("(sched=Sim(threads=4),seed=1)")
        self.assertIn(b"event serialized: 60", result.stderr)
        self.assertIn(b"event lost: 0", result.stderr)
        self.assertEqual(data["search"][0]["simulation"]["interleave"], "slots")
        again, _ = self.report("(sched=Sim(threads=4,interleave=atomics),seed=1)")
        self.assertEqual(again["search"][0]["simulation"]["interleave"], "atomics")

    def test_interleaved_failure_has_replayable_tape(self):
        self.source(LOST.replace('event "lost"', 'panic("lost an increment")'))
        data, result = self.report("--seed=1", "--search=guided", status=1)
        self.assertTrue(data["search"][0]["confirmed"])
        token = re.search(rb"--replay ([0-9a-f]{64})", result.stderr)
        self.assertIsNotNone(token, result.stderr)
        self.assertIn(b"runnable", result.stderr)
        replay, repeated = self.report("--replay", token[1].decode(), status=1)
        self.assertIn(b"exact replay", repeated.stderr)
        self.assertIn(b"lost an increment", repeated.stderr)
        self.assertEqual(replay["search"][0]["replayed"], 1)

    def test_replay_restores_overridden_scheduler_and_logical_core_count(self):
        self.source(LOST.replace("threads=4, interleave=atomics", "threads=4")
                    .replace("thread.available() == 4", "thread.available() == 7")
                    .replace('event "lost"', 'panic("override failure")'))
        _, failure = self.report("(sched=Sim(threads=7,interleave=atomics),seed=54)", status=1)
        token = re.search(rb"--replay ([0-9a-f]{64})", failure.stderr)
        self.assertIsNotNone(token, failure.stderr)
        data, replay = self.report("--replay", token[1].decode(), status=1)
        self.assertIn(b"exact replay", replay.stderr)
        self.assertIn(b"override failure", replay.stderr)
        self.assertEqual(data["search"][0]["simulation"]["threads"], 7)
        self.assertEqual(data["search"][0]["simulation"]["interleave"], "atomics")

    def test_timers_resume_only_when_virtual_deadline_arrives(self):
        self.source("""worker(int i) {
    if i==1 { sleep(1ms) } else { sleep(4ms) }
    return clock.now()
}
sim "timers" (runs=25,sched=Sim(threads=5)) {
    assert clock.monotonic() == 0ns
    a = spawn worker(1)
    b = spawn worker(2)
    assert await b == 4ms
    assert await a == 1ms
    assert clock.now() == 4ms
}
""")
        data, _ = self.report()
        stats = data["search"][0]["determinism"]
        self.assertEqual(stats["clock"]["matches"], 25 * 6)
        self.assertEqual(stats["scheduling"]["status"], "matched")

    def test_thread_scope_preserves_sleeping_workers_timer_deadlines(self):
        self.source("""worker(int i) {
    if i==1 { sleep(1ms) } else { sleep(4ms) }
}
sim "scoped timers" (runs=100,sched=Sim(threads=4)) {
    thread.scope {
        thread.start(worker,1)
        thread.start(worker,2)
    }
    assert clock.now()==4ms
}
""")
        for seed in (1, 77):
            data, _ = self.report(f"--seed={seed}")
            detail = data["search"][0]["determinism"]
            self.assertEqual(detail["outcome"]["matches"], 100)
            self.assertEqual(detail["clock"]["status"], "matched")

    def test_native_thread_calls_in_simulation(self):
        self.source("""noinline square(int x) { sleep(1ms); return x*x }
noinline fork(int x) {return thread.start(square,x)}
noinline relay(h) {return h}
noinline finish(h) {return join(h)}
noinline task(int x) {return x+3}
sim "thread call packets" (runs=25,sched=Sim(threads=4)) {
    t=spawn task(12)
    h=relay(fork(7))
    assert finish(h)==49
    assert await t==15
    assert clock.now()==1ms
}
""")
        data,_=self.report("--seed=1","--no-cache")
        detail=data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"],25)
        self.assertEqual(detail["clock"]["matches"],50)
        self.assertEqual(detail["scheduling"]["status"],"matched")
        self.assertEqual(data,self.report("--seed=1")[0])
        inference=self.command("sim","--seed=1","--inference-all","--require-algebraic-result","--format=json")
        self.assertIn(b"fork: algebraic result Thread(int)",inference.stdout)
        self.assertIn(b"task: algebraic result int",inference.stdout)
        self.assertIn(b"inference report complete: 5 instances",inference.stdout)
        self.assertNotIn(b"PASS thread call packets",inference.stderr)

    def test_native_void_task_packets(self):
        self.source("""
noinline worker(int n) {
    if n<0 { panic("void failure") }
    assert n==7
}
sim "void packets" (runs=25,sched=Sim(threads=4)) {
    a=spawn worker(7)
    await a
    bad=spawn worker(-1)
    match await bad { panic(reason)=>assert reason=="void failure" }
    spawn worker(7)
}
""")
        data, _ = self.report("--seed=1","--no-cache")
        detail = data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"],25)
        self.assertEqual(detail["scheduling"]["status"],"matched")

    def test_native_scalar_and_product_task_packets(self):
        self.source("""struct Pair { int a; float b }
noinline work(Pair p,int d) {
    if d<0 { panic("bad product") }
    return p.a+d,p.b*2.0,true,d,9
}
noinline scalar(int x) { return x*x }
noinline managed(str s) { return s+"!" }
sim "native packets" (runs=25,sched=Sim(threads=4)) {
    a=spawn work(Pair(3,1.25),4)
    b=spawn work(Pair(7,2.5),8)
    c=spawn scalar(6)
    d=spawn managed("x")
    bad=spawn work(Pair(1,1.0),-1)
    x,y,z,u,v=await a
    assert x==7 && y==2.5 && z && u==4 && v==9
    assert await c==36
    e,f,g,h,i=await b
    assert e==15 && f==5.0 && g && h==8 && i==9
    assert await d=="x!"
    match await bad { panic(reason)=>assert reason=="bad product" }
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        detail = data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"], 25)
        self.assertEqual(detail["scheduling"]["status"], "matched")
        cached, _ = self.report("--seed=1")
        self.assertEqual(data, cached)

    def test_native_thread_worker_packets_in_simulation(self):
        self.source("""
struct Pair { int a; float b }
noinline worker(Pair p,int n) { return p.a+n,p.b*2.0 }
noinline empty(int n) { assert n==7 }
noinline managed(str s) { return s+"!" }
sim "native thread packets" (runs=25,sched=Sim(threads=4)) {
    a=thread.start(worker,Pair(7,1.5),3,name="native",stack=256KiB)
    b=thread.start(managed,"x")
    c=thread.start(empty,7)
    x,y=join(a)
    assert x==10 && y==3.0
    assert join(b)=="x!"
    join(c)
    thread.scope { thread.start(empty,7) }
}
""")
        data, _ = self.report("--seed=1","--no-cache")
        detail=data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"],25)
        self.assertEqual(detail["scheduling"]["status"],"matched")

    def test_native_unique_worker_results_in_simulation(self):
        self.source("""
noinline worker(int n) {if n<0 {panic("bad")}; return "value"+str(n)}
noinline literal_worker(int n) {return "abc" if n==0 else "defg"}
noinline identity(str s) {return s}
sim "native owned worker packets" (runs=25,sched=Sim(threads=4)) {
    a=spawn worker(7)
    b=thread.start(worker,9)
    c=spawn literal_worker(1)
    d=spawn identity("static")
    e=thread.start(identity,"static thread")
    x=await a
    y=join(b)
    assert x.len()==6 && y.len()==6
    assert (await c).len()==4
    assert (await d).len()==6 && join(e).len()==13
    bad=thread.start(worker,-1)
    match join(bad) {err(reason)=>assert reason=="Panicked"}
    spawn worker(13)
}
""")
        data, _ = self.report("--seed=1","--no-cache")
        detail=data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"],25)
        self.assertEqual(detail["scheduling"]["status"],"matched")

    def test_native_typed_outcomes_inside_simulated_workers(self):
        self.source("""struct Bad { int code }
noinline int err(Bad) fail(int n) {if n<0 {return err(Bad(n))};return n}
noinline worker(int n) {return match fail(n) {ok(v)=>v;err(Bad e)=>e.code+10}}
sim "typed workers" (runs=25,sched=Sim(threads=4)) {
    a=spawn worker(-3)
    b=thread.start(worker,7)
    assert await a==7
    assert join(b)==7
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        detail = data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"], 25)
        self.assertEqual(detail["control"]["status"], "matched")
        self.assertEqual(detail["scheduling"]["status"], "matched")

    def test_native_typed_await_escapes_simulated_workers(self):
        self.source("""struct Bad { int code }
struct Other { int code }
struct Wide { int64 code; int64 extra }
noinline worker(int n) {
    sleep(1ms)
    if n<0 {return err(Bad(n))}
    if n==0 {return err(Other(17))}
    if n==1 {return panic(Wide(5,123456789))}
    return n+1
}
noinline plain(int n) {sleep(2ms); return n}
sim "typed outcomes" (runs=20,sched=Sim(threads=3)) {
    thread_job=thread.start(plain,7)
    for n in [-3,0,1,4] {
        a=spawn worker(n)
        match await a {
            ok(v)=>{assert v==5}
            err(Bad b)=>{assert b.code==-3}
            err(Other o)=>{assert o.code==17}
            panic(Wide w)=>{assert w.code==5 && w.extra==123456789}
        }
    }
    assert join(thread_job)==7
    assert clock.monotonic()>=4ms
    event "completed"
}
""")
        data, result = self.report("--seed=1", "--no-cache")
        self.assertIn(b"event completed: 20", result.stderr)
        await_line = next(j for j, line in enumerate(self.path.read_text().splitlines(), 1) if "match await a" in line)
        failures = [row for row in data["coverage"] if row["line"] == await_line and row["kind"] == "check" and row["outcome"] in ("err.Bad", "err.Other", "panic.Wide")]
        self.assertEqual(sorted(row["outcome"] for row in failures), ["err.Bad", "err.Other", "panic.Wide"])
        self.assertTrue(all(row["hits"] == 20 for row in failures))
        detail = data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"], 20)
        for key in ("control", "scheduling", "clock"):
            self.assertEqual(detail[key]["status"], "matched")

    def test_native_owned_string_outcomes_in_deterministic_simulation(self):
        self.source("""struct First { str message; int code }
struct Second { str message; int code }
noinline worker(int n) {
    sleep(1ms)
    if n<0 { return err(First(str(n), n)) }
    if n==0 { return err(Second(str(n), 42)) }
    return n
}
sim "owned messages" (runs=10,sched=Sim(threads=3)) {
    for n in [-3,0,9] {
        a=spawn worker(n)
        match await a {
            ok(v)=>{assert v==9}
            err(First f)=>{assert f.message=="-3" && f.message.len()==2 && f.code==-3}
            err(Second f)=>{assert f.message=="0" && f.message.len()==1 && f.code==42}
            err(_)=>{assert false}
        }
    }
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        detail = data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"], 10)
        self.assertEqual(detail["scheduling"]["status"], "matched")
        self.assertEqual(detail["clock"]["status"], "matched")

    def test_native_header_list_outcomes_in_deterministic_simulation(self):
        self.source("""struct Bad {list(str) names;int code}
noinline worker(int n) {
    sleep(1ms)
    if n<0 {return err(Bad([str(n),str(n+1)],n))}
    return n
}
sim "owned names" (runs=5,sched=Sim(threads=3)) {
    for n in [-3,9] {
        a=spawn worker(n)
        match await a {
            ok(v)=>{assert v==9}
            err(Bad b)=>{assert b.names.len()==2 && b.code==-3}
            err(_)=>{assert false}
        }
    }
}
""")
        data,_=self.report("--seed=1","--no-cache")
        detail=data["search"][0]["determinism"]
        self.assertEqual(detail["outcome"]["matches"],5)
        self.assertEqual(detail["scheduling"]["status"],"matched")

    def test_native_typed_failure_destroyer_inside_simulated_worker(self):
        self.source("""linear(close,fail=rollback) struct Ticket {int id}
close(Ticket t) { _=destruct t }
struct Cleanup {int code}
rollback(Ticket t) {id=destruct t;panic(Cleanup(id))}
struct Bad {int code}
noinline worker(int n) {
    sleep(1ms)
    t=Ticket(n)
    if n<0 {return err(Bad(n))}
    close(t)
    return n
}
sim "typed cleanup" (runs=5,sched=Sim(threads=3)) {
    for n in [-3,7] {
        a=spawn worker(n)
        match await a {ok(v)=>{assert v==7} panic(Cleanup c)=>{assert c.code==-3} err(Bad b)=>{assert false} err(_)=>{assert false}}
    }
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        self.assertEqual(data["search"][0]["determinism"]["outcome"]["matches"], 5)

    def test_native_owned_list_failure_in_simulation(self):
        self.source("""struct Bad {list(int) numbers; int code}
noinline worker(int n) {
    sleep(1ms)
    if n<0 {return err(Bad([n,n+1,n+2],n))}
    return n
}
sim "owned list error" (runs=5,sched=Sim(threads=3)) {
    for n in [-3,9] {
        a=spawn worker(n)
        match await a {
            ok(v)=>{assert v==9}
            err(Bad b)=>{assert sum(b.numbers)==-6;assert b.numbers[0]==-3;assert b.numbers.len()==3;assert b.code==-3}
            err(_)=>{assert false}
        }
    }
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        self.assertEqual(data["search"][0]["determinism"]["outcome"]["matches"], 5)

    def test_native_nested_list_failure_in_simulation(self):
        self.source("""struct Bad {list(list(int)) numbers;int code}
noinline worker(int n) {
    sleep(1ms)
    if n<0 {return err(Bad([[n,n+1],[n+2,n+3]],n))}
    return n
}
sim "nested list error" (runs=5,sched=Sim(threads=3)) {
    for n in [-3,9] {
        a=spawn worker(n)
        match await a {
            ok(v)=>{assert v==9}
            err(Bad b)=>{assert sum(b.numbers[0])==-5;assert sum(b.numbers[1])==-1;assert b.numbers.len()==2;assert b.code==-3}
            err(_)=>{assert false}
        }
    }
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        self.assertEqual(data["search"][0]["determinism"]["outcome"]["matches"], 5)

    def test_native_static_and_owned_fields_in_simulated_outcome(self):
        self.source("""struct Bad {str label; str message; int code}
noinline worker(int n) { sleep(1ms);return err(Bad("static",f"error {n}",n)) }
sim "static and owned fields" (runs=5,sched=Sim(threads=3)) {
    a=spawn worker(7)
    match await a {
        err(Bad b)=>{assert b.label=="static";assert b.message=="error 7";assert b.code==7}
        err(_)=>{assert false}
    }
}
""")
        data, _ = self.report("--seed=1", "--no-cache")
        self.assertEqual(data["search"][0]["determinism"]["outcome"]["matches"], 5)

    def test_native_owned_simulated_failure_reports_secondary(self):
        self.source("""struct First { str message; int code }
struct Second { int code; str message }
noinline worker(int n) {
    sleep(1ms)
    if n<0 { return err(First(str(n), n)) }
    return panic(Second(42,str(n)))
}
sim "owned messages fail" (runs=1,sched=Sim(threads=3)) {
    spawn worker(-3)
    spawn worker(0)
}
""")
        result = self.command("sim", "--seed=1", "--check-determinism", status=1)
        self.assertIn(b"panic at line 6: Second {code=42, message=0}\n"
                      b"secondary err at line 5: First {message=-3, code=-3}\n", result.stderr)

    def test_native_simulated_orphan_diagnostics_keep_both_nominal_payloads(self):
        self.source("""struct Bad { int code }
struct Wide { int64 code; int64 extra }
noinline first(int n) { return err(Bad(n)) }
noinline second(int n) { return panic(Wide(n,42)) }
sim "native primary secondary" (runs=1,sched=Sim(threads=3)) {
    spawn first(7)
    spawn second(9)
}
""")
        data, result = self.report("--seed=1", status=1)
        self.assertIn(b"panic at line 4: Wide {code=9, extra=42}\nsecondary err at line 3: Bad {code=7}", result.stderr)
        self.assertEqual(data["search"][0]["determinism"]["outcome"]["status"], "matched")
        self.source("""struct Bad { int code }
noinline first(int n) { return err(Bad(n)) }
sim "typed secondary only" (runs=1,sched=Sim(threads=3)) {
    spawn first(7)
    panic("parent")
}
""")
        data, result = self.report("--seed=1", status=1)
        self.assertIn(b"panic at line 5: parent\nsecondary err at line 2: Bad {code=7}", result.stderr)
        self.assertEqual(data["search"][0]["determinism"]["outcome"]["status"], "matched")

    def test_worker_handles_share_simulated_time_and_ownership(self):
        self.source("""worker(int i) { sleep(1ms); return clock.now(),str(i) }
nested(int i) { t=thread.start(worker,i,core=1); return join(t) }
sim "threads" (runs=25,sched=Sim(threads=3,interleave=atomics)) {
    a=thread.start(nested, 7, core=2, name="virtual", stack=64KiB)
    b=thread.start(worker, 4)
    t,x=join(a)
    u,y=join(b)
    assert t==1ms
    assert u==1ms
    assert x=="7"
    assert y=="4"
}
""")
        data, _ = self.report()
        stats = data["search"][0]["determinism"]
        self.assertEqual(stats["clock"]["matches"], 25 * 4)
        self.assertEqual(stats["scheduling"]["status"], "matched")

    def test_thread_worker_launch_and_cleanup_validate_simulated_resources(self):
        for option, line, reason in [("core=4", 3, "Denied"), ("stack=1", 4, "Panicked"),
                                     ('name="1234567890123456"', 3, "TooLong"),
                                     ('name="a\\0b"', 3, "InvalidEncoding")]:
            with self.subTest(option=option):
                self.source("""worker(int i) { return i*i }
sim "bounds" (runs=1,sched=Sim(threads=4)) {
    t=thread.start(worker,7,%s)
    assert join(t)==49
}
""" % option)
                _, failure = self.report("--no-cache", status=1)
                self.assertIn(f"err at line {line}: {reason}".encode(), failure.stderr)

    def test_atomic_interleaving_inside_thread_workers(self):
        self.source(LOST.replace("spawn update()", "thread.start(update)")
                    .replace("await a", "join(a)").replace("await b", "join(b)"))
        _, result = self.report("--seed=1")
        self.assertIn(b"event lost:", result.stderr)
        self.assertIn(b"event serialized:", result.stderr)

    def test_parent_and_worker_diagnostics_survive_cleanup(self):
        for start, message in [("thread.start(worker)", "err at line 4: Panicked"),
                               ("spawn worker()", "panic at line 1: child")]:
            with self.subTest(start=start):
                self.source("""worker() { panic("child") }
sim "failure" {
    t=%s
    panic("parent")
}
""" % start)
                _, failure = self.report("--no-cache", status=1)
                self.assertIn(b"panic at line 4: parent", failure.stderr)
                self.assertIn(f"secondary {message}".encode(), failure.stderr)

    def test_ordinary_and_simulated_workers_use_independent_contexts(self):
        self.source("""worker(int i) { sleep(1ms); return clock.now(),str(i) }
nested(int i) { t=thread.start(worker,i); return join(t) }
test "virtual" (cases=5,sched=Sim(threads=3)) { u,y=nested(7); assert u==1ms; assert y=="7" }
test "real" { u,y=nested(4); assert u>1ms; assert y=="4" }
""")
        result = self.command("test")
        self.assertIn(b"PASS real", result.stdout)
        self.assertIn(b"PASS virtual", result.stdout)

    def test_scheduler_is_pinned_across_nested_defaults(self):
        self.source("""helper() { return clock.now() }
sim "test" (sched=Sim(threads=4)) {
    apply (sched=Scheduler(threads=2)) {
        a=spawn helper()
        assert await a==0ns
        assert thread.available()==4
    }
}
""")
        self.report()

    def test_a_nested_scheduler_block_waits_for_its_tasks(self):
        self.source("""add(atomic long *total, int n) {
    sleep(1ms)
    for i in 1..n { total->add(1) }
}
sum(int workers) {
    atomic long total
    apply (sched=Scheduler(threads=workers)) {
        for i in 1..4 { spawn add(&total, 10) }
    }
    return total.load()
}
within(int workers) {
    apply (sched=Scheduler()) {
        t = spawn sum(workers)
        inner = sum(1)
        return inner + await t
    }
}
test "tasks" (sched=Sim(threads=4)) {
    assert sum(1) == 40
    outer = spawn within(3)
    assert sum(2) == 40
    assert await outer == 80
    match sum(0) {
        ok(v) => assert false
        err(e) => assert e == "Denied"
    }
}
print(sum(2), within(1))
""")
        self.assertEqual(self.command("run").stdout, b"40 80\n")
        self.assertIn(b"PASS tasks", self.command("test").stdout)

    def test_a_nested_scheduler_block_reports_what_its_tasks_leave(self):
        source = """struct Bad { int code; str why }
struct Halt { int at }
noinline work(int n) {
    sleep(1ms)
    if n == 3 { return err(Bad(n, f"three {n}")) }
    if n == 5 { panic(Halt(n)) }
    if n == 6 { return err("six") }
    return n
}
noinline block(int n) {
    apply (sched=Scheduler(threads=2)) {
        spawn work(n)
        t = spawn work(n + 1)
        x = await t
        apply (sched=Scheduler()) { spawn work(n + 2) }
        return x
    }
}
noinline show(int n) {
    match block(n) {
        ok(v) => return f"ok {v}"
        err(Bad b) => return f"bad {b.code} {b.why}"
        panic(Halt h) => return f"halt {h.at}"
        err(e) => return f"err {e}"
        panic(p) => return f"panic {p}"
    }
}
test "blocks" (sched=Sim(threads=3)) {
CHECKS}
for n in 0..7 { print(show(n)) }
"""
        expected = ["ok 1", "bad 3 three 3", "bad 3 three 3", "halt 5", "halt 5", "halt 5", "err six", "ok 8"]
        self.source(source.replace("CHECKS", "".join(f'    assert show({n}) == "{x}"\n' for n, x in enumerate(expected))))
        self.assertEqual(self.command("run").stdout.decode().splitlines(), expected)
        self.assertIn(b"PASS blocks", self.command("test").stdout)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_catch_native_header_span:", listing)
        self.assertIn(b"\nrt_unique_format_native_parts_plain:", listing)
        self.assertIn(b"\nrt_move_unique_whole_text:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.assertNotIn(b"\nrt_catch:", listing)

    def test_a_nested_scheduler_block_is_explored_to_its_end(self):
        source = """atomic int x
worker() { n=x.load(); x.store(n+1) }
both() {
    apply (sched=Scheduler(threads=2)) {
        spawn worker()
        spawn worker()
    }
    return x.load()
}
sim "nested" (runs=40,sched=Sim(threads=3,interleave=atomics)) {
    n = both()
    assert n >= 1 && n <= 2
}
"""
        self.source(source)
        checked = self.command("check", "--interleave", "1000")
        self.assertIn(b"nested: 6 schedules explored", checked.stdout)
        self.assertIn(b"search exhausted", checked.stdout)
        self.report()
        self.source(source.replace("n >= 1", "n == 2"))
        self.assertIn(b"AssertionFailed", self.command("check", "--interleave", "1000", status=1).stderr)
        self.report("--seed=1", status=1)

    def test_functions_with_rebuilt_bodies_stay_simulated(self):
        self.source("""#import <thread>
atomic int total
inline twice(int n) { return n * 2 }
noinline work(int n) {
    sleep(1ms)
    return n * 2
}
noinline inlined(int n) {
    a = twice(n)
    t = spawn work(a)
    u = spawn work(n)
    sleep(3ms)
    return await u + await t
}
noinline unrolled(int n) {
    s = 0
    unroll(2) for i in 1..n {
        t = spawn work(i)
        u = spawn work(n)
        s += await t
        s += await u
    }
    return s
}
noinline tasks(int n) {
    saved0 int a = n + 1
    t = spawn work(a)
    u = spawn work(n)
    b = await u
    return a + b + await t
}
noinline threads(int n) {
    saved0 int a = n + 1
    h = thread.start(work, a)
    b = thread.join(h)
    return a + b
}
noinline steps(int n) {
    arg0 int a = n + 1
    start = clock.now()
    sleep(5ms)
    total.add(a)
    assert clock.now() - start == 5ms
    return a
}
test "pins" (sched=Sim(threads=2,interleave=atomics)) {
    assert inlined(3) == 18
    assert unrolled(3) == 30
    assert tasks(3) == 18
    assert threads(3) == 12
    assert steps(3) == 4 && total.load() == 4
}
""")
        self.assertIn(b"PASS pins", self.command("test").stdout)

    def test_parallel_host_worker_pool_is_rejected_inside_helpers(self):
        self.source("""helper(int n) { par for i in 0..n { assert i>=0 } }
sim "test" { helper(20) }
""")
        result = self.command("sim", status=1)
        self.assertIn(b"no model for parallel worker pools", result.stderr)

    def test_mixed_thread_and_task_atomic_schedules_match_bounded_exploration(self):
        source = """atomic int x
worker() { n=x.load(); x.store(n+1) }
sim "mixed" (runs=24,sched=Sim(threads=3,interleave=atomics)) {
    t=spawn worker()
    thread.scope { thread.start(worker); thread.start(worker) }
    await t
    assert x.load() <= 3
}
"""
        self.source(source)
        checked = self.command("check", "--interleave", "1000")
        self.assertIn(b"90 schedules explored", checked.stdout)
        self.assertIn(b"search exhausted", checked.stdout)
        data, _ = self.report()
        self.assertEqual(data["cases"], 24)
        self.source(source.replace("<= 3", "== 3"))
        failure = self.command("check", "--interleave", "1000", status=1)
        self.assertIn(b"AssertionFailed", failure.stderr)
        _, failure = self.report("--seed=1", status=1)
        self.assertIn(b"AssertionFailed", failure.stderr)

    def test_nested_fibers_transfer_utf8_strings_and_lists(self):
        self.source("""leaf(str label, int n) {
    sleep(5us)
    return label + str(n), [n,n+1,n+2]
}
node(int n) {
    t = spawn leaf("α",n)
    u = spawn leaf("β",n+4)
    name, numbers = await t
    suffix, other = await u
    return name + suffix, numbers[2] + other[2]
}
sim "children" (runs=40,sched=Sim(threads=6)) {
    a = spawn node(1)
    b = spawn node(5)
    name, value = await b
    assert name=="α5β9"
    assert value==18
    one, two = await a
    assert one=="α1β5"
    assert two==10
}
""")
        self.report("--seed=5", "--target=v1")
        self.report("--seed=5", "--target=v3")

    def test_atomic_pointer_is_live_while_parent_fiber_sleeps(self):
        self.source("""waitfree ticket(atomic wrap int *p) { return p->fetch_add(1) }
sim "tickets" (runs=20,sched=Sim(threads=64,interleave=atomics)) {
    atomic wrap int n
    a=spawn ticket(&n)
    b=spawn ticket(&n)
    sleep(10ms)
    x=await a
    y=await b
    assert n.load()==2
    assert x!=y
}
""")
        self.report()

    def test_child_failure_does_not_replace_other_task_results(self):
        self.source("""worker(int n) {
    sleep(100ns)
    if n<0 { panic("bad " + str(n)) }
    return "ok " + str(n)
}
sim "propagate" (runs=15) {
    a=spawn worker(-1)
    b=spawn worker(3)
    match await a { panic(reason) => { assert reason=="bad -1"; event "caught" } }
    assert await b=="ok 3"
}
""")
        data, result = self.report()
        self.assertIn(b"event caught: 15", result.stderr)
        self.assertEqual(data["search"][0]["determinism"]["events"]["matches"], 15)

    def test_child_errors_and_root_cleanup_finish_before_next_trial(self):
        self.source("""worker(int n) {
    t=str(n) + str(n)
    sleep(2us)
    if n > 0 { err(t) }
}
sim "drain" (runs=4) {
    spawn worker(12)
    spawn worker(14)
}
""")
        _, result = self.report("--seed=3", "--no-cache", status=1)
        self.assertIn(b"1212", result.stderr)
        self.assertIn(b"1414", result.stderr)

    def test_same_function_real_and_virtual_scheduler_bindings_remain_distinct(self):
        self.source("""worker() { sleep(1ms); return clock.monotonic() }
test "ordinary" (sched=Scheduler(threads=2)) {
    t = spawn worker()
    assert await t > 1ms
}
sim "virtual" (sched=Sim(threads=2)) {
    t = spawn worker()
    assert await t == 1ms
}
""")
        for _ in range(2):
            self.command("test")
            self.report()

    def test_random_faults_timers_and_property_draws_are_compared(self):
        self.source("""sim "dimensions" (seed=12,runs=8) {
    property int x
    sleep(1us)
    x1=rand()
    if chaos("flaky",0.5) { event "fault" }
    assert clock.monotonic()==1us
    if x==x1 { event "equal" }
}
""")
        data, _ = self.report()
        stats = data["search"][0]["determinism"]
        for name in ("properties", "random", "faults", "outcome"):
            self.assertEqual(stats[name]["matches"], 8)
        self.assertEqual(stats["clock"]["matches"], 16)
        self.assertEqual(stats["lifecycles"]["status"], "unmeasured")

    def test_tasks_account_stack_reservations_and_drain_on_failure(self):
        self.source("""worker(int i) {
    sleep(1s)
    return i
}
batch() heap(256 KiB) {
    for i in 0..32 { spawn worker(i) }
}
sim "too many" { batch() }
""")
        result = self.command("sim", "--no-cache", status=1)
        self.assertIn(b"OutOfMemory", result.stderr)

    def test_ready_queue_and_tied_deadlines_grow_and_release(self):
        self.source("""atomic int finished
worker(int i) {
    sleep((i % 7 + 1) * 1ms)
    assert clock.now() == (i % 7 + 1) * 1ms
    _ = finished.add(1)
}
sim "timers" (runs=3,sched=Sim(threads=128)) {
    for i in 0..155 { spawn worker(i) }
    sleep(8ms)
    assert finished.load() == 156
}
""")
        self.report("--seed=10","--require-algebraic-result")

    def test_repeated_spawn_await_releases_each_stack_under_a_small_heap(self):
        self.source("""work(int n) { return n+1 }
batch() heap(128 KiB) {
    for i in 0..128 {
        t = spawn work(i)
        assert await t == i+1
    }
}
sim "serial stack reuse" (runs=2) { batch() }
""")
        self.report("--require-algebraic-result")

    def test_helper_context_is_instantiated_from_test_and_sim_roots(self):
        self.source("""twice(int v) { return v*2 }
nested(int v) { t=spawn twice(v); return await t }
test "local" (sched=Scheduler()) { assert nested(7)==14 }
sim "virtual" (sched=Sim(threads=3,interleave=atomics)) { assert nested(4)==8 }
""")
        self.command("check")
        self.command("test")
        self.report()
        records = self.command("query", "--format=json", "select function,context from instances")
        rows = json.loads(records.stdout)
        nested = {item["context"] for item in rows if item["function"] == "nested"}
        self.assertEqual(nested, {"*.sched=Scheduler@3:15", "*.sched=Sim(threads=3,interleave=atomics)"})
        self.assertEqual([item["context"] for item in rows if item["function"] == "twice"], [""])

    def test_unreachable_scheduler_in_a_different_context_does_not_cover_an_invalid_use(self):
        self.source("""twice(int v) { return v*2 }
nested(int v) { t=spawn twice(v); return await t }
sim "virtual" { assert nested(4)==8 }
print(nested(5))
""")
        result = self.command("check", status=1)
        self.assertIn(b"spawn requires a scheduler", result.stderr)

    def test_required_coverage_and_sql_exclude_determinism_confirmation_runs(self):
        self.source("""sim "requirements" (runs=14,sched=Sim(threads=2)) {
    property bool x
    sometimes(x)
    event "body"
}
""")
        data, _ = self.report("--seed=21")
        self.assertEqual(data["cases"], 14)
        rows = self.command("query", "--format=json", "select hits from coverage where kind='event'")
        self.assertEqual(json.loads(rows.stdout), [{"hits": 14}])

    def test_virtual_output_compared_without_exposing_payloads(self):
        self.source("""say(str text, int n) {
    print(text, n, [n,n+1], text[:], sep="|")
}
sim "output" (runs=7) {
    property int n where 1 <= n <= 20
    say("private output marker",n)
}
""")
        report, result = self.report()
        self.assertEqual(report["search"][0]["determinism"]["outputs"]["status"], "matched")
        self.assertNotIn(b"private output marker", result.stdout + result.stderr)
        self.assertNotIn(b"private output marker", self.command("sim").stdout)
        self.assertNotIn(b"private output marker",
                         self.command("query", "select * from coverage", "--format=json").stdout)
