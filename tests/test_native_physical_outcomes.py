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
