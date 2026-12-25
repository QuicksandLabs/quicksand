from test_native_thread_outcomes import OutcomeCase


class NativePhysicalOutcomes(OutcomeCase):
    worker = """#import <thread>
#from <sched> import Scheduler
struct Bad { str message; int code }
noinline int err(Bad | OutOfMemory) work(int n) {
    if n==1 { return err(Bad("static",n)) }
    if n==2 { return err(Bad(f"dynamic {n}",n)) }
    return n
}
noinline int err(Bad | OutOfMemory) relay(int n) { return work(n) }
"""

    def test_distinct_constructors_share_nominal_identity(self):
        self.source(self.worker + """
for n in 0..3 {
    match relay(n) {
        ok(v)=>print("ok", v)
        err(Bad b)=>print(b.message,b.code)
        err(e)=>print("other",e)
    }
}
""")
        self.outputs({0: "ok 0\nstatic 1\ndynamic 2 2\nok 3\n"})
        self.identical_builds()

    def test_worker_boundaries_keep_the_constructions_layout(self):
        source = self.worker + """
void err panic tasks(int n) {
    apply(sched=Scheduler(threads=2)) {
        a=spawn relay(n)
        match await a {
            ok(v)=>print("ok",v)
            err(Bad b)=>print(b.message,b.code)
            err(e)=>print("other",e)
        }
    }
}
void err panic threads(int n) {
    a=thread.start(relay,n)
    match thread.join(a) {
        ok(v)=>print("ok",v)
        err(Bad b)=>print(b.message,b.code)
        err(e)=>print("other",e)
    }
}
"""
        self.source(source + "for n in 0..3 { tasks(n); threads(n) }\n")
        self.outputs({0: "ok 0\nok 0\nstatic 1\nstatic 1\ndynamic 2 2\ndynamic 2 2\nok 3\nok 3\n"})
        self.identical_builds()
        self.source(source + """
test "mixed physical alternatives" (sched=Sim(threads=3)) {
    for n in 0..3 { tasks(n); threads(n) }
}
""")
        self.assertIn(b"PASS mixed physical alternatives", self.command("test").stdout)

    def test_root_reports_both_layouts(self):
        self.source("\n\nstruct Bad" + self.worker.split("struct Bad", 1)[1] + "print(relay(read_int(stdin)))\n")
        self.uncaught(1, "err at line 5: Bad {message=static, code=1}\n")
        self.uncaught(2, "err at line 6: Bad {message=dynamic 2, code=2}\n")


    def test_multiple_fields_have_independent_construction_layouts(self):
        from itertools import product
        for count in (2, 3):
            variants = list(product((0, 1), repeat=count))
            fields = "; ".join(f"str s{j}" for j in range(count))
            source = f"struct Bad {{ {fields}; int n }}\nnoinline int err(Bad | OutOfMemory) work(int n) {{\n"
            expected = []
            for k, variant in enumerate(variants):
                args = [f'f"owned{j} {{n}}"' if owned else f'"static{j}"'
                        for j, owned in enumerate(variant)]
                source += f"    if n=={k} {{ return err(Bad({', '.join(args)}, n)) }}\n"
                expected.append(" ".join([f"owned{j} {k}" if owned else f"static{j}"
                                          for j, owned in enumerate(variant)] + [str(k)]))
            source += "    return n\n}\n"
            source += "noinline int err(Bad | OutOfMemory) relay(int n) { return work(n) }\n"
            fields = ", ".join(f"b.s{j}" for j in range(count))
            source += (f"for n in 0..{len(variants)} {{ match relay(n) {{ ok(v)=>print(\"ok\",v) "
                       f"err(Bad b)=>print({fields}, b.n) err(e)=>print(e) }} }}\n")
            expected.append(f"ok {len(variants)}")
            with self.subTest(fields=count):
                self.source(source)
                self.outputs({0: "\n".join(expected) + "\n"})
                self.identical_builds()

    def test_static_catch_destroys_secondary_owned_diagnostic(self):
        # The accumulated payload allocation would exceed this heap
        # ceiling if caught static reasons discarded their secondary
        # typed cleanup packet without destroying its unique string.
        self.source("""#from <sched> import Scheduler
struct Bad { str text; int code }
noinline int err worker(int n) {
    if n>=0 { return err(Bad(f"child {n}", n)) }
    return 0
}
noinline int err primary() { return err("primary") }
noinline int err panic pair(int n) {
    apply(sched=Scheduler(threads=2)) {
        spawn worker(n)
        return primary()
    }
}
noinline int err panic repeat() heap(32768) {
    total=0
    for n in 0..2000 {
        match pair(n) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.code
            err(e)=>total+=e.len()
        }
    }
    return total
}
print(repeat())
""")
        self.outputs({0: "14007\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_catch_native_header_span:", listing)
        self.assertIn(b"\nrt_release_reason_native_only:", listing)
        self.assertNotIn(b"\nrt_catch:", listing)
        self.identical_builds()

    def test_self_tail_loop_preserves_owned_failures_across_workers(self):
        source = """#import <thread>
#from <sched> import Scheduler
struct Bad { str text; int code }
noinline int err(Bad | OutOfMemory) panic step(int n, int code) {
    if n<=0 {
        if code==1 { return err(Bad("static",code)) }
        if code==2 { return err(Bad(f"dynamic {code}",code)) }
        return code
    }
    become step(n-1, code)
}
void err panic tasks() {
    apply(sched=Scheduler(threads=2)) {
        for i in 0..3 {
            t=spawn step(100000,i)
            match await t { ok(v)=>print("ok",v) err(Bad b)=>print(b.text,b.code) err(e)=>print(e) panic(p)=>print(p) }
        }
    }
    for i in 0..3 {
        t=thread.start(step,100000,i)
        match thread.join(t) { ok(v)=>print("ok",v) err(Bad b)=>print(b.text,b.code) err(e)=>print(e) }
    }
}
"""
        self.source(source + "tasks()\n")
        self.outputs({0: "ok 0\nstatic 1\ndynamic 2 2\nok 3\n" * 2})
        self.identical_builds()
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_task_spawn_native_outcome_raw:", listing)
        self.assertIn(b"\nrt_thread_start_native_outcome_words:", listing)
        self.assertNotIn(b"\nrt_tail_begin:", listing)
        self.source(source + 'test "native tail worker" (sched=Sim(threads=3)) { tasks() }\n')
        self.assertIn(b"PASS native tail worker", self.command("test").stdout)
