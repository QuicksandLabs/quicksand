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

    def test_sibling_tail_worker_uses_one_native_outcome_packet(self):
        source = """#import <thread>
#from <sched> import Scheduler
struct Bad { str text; int code }
struct Wide { long values; long n }
noinline int err(Bad | Wide | OutOfMemory) panic odd(int n, int code) {
    if n<=0 {
        if code==1 { return err(Bad("static",code)) }
        if code==2 { return err(Wide(100+code,999)) }
        return code+10
    }
    become even(n-1,code)
}
noinline int err(Bad | Wide | OutOfMemory) panic even(int n,int code) {
    if n<=0 {
        if code==1 { return err(Bad(f"dynamic {code}",code)) }
        if code==2 { return err(Wide(200+code,888)) }
        return code+20
    }
    become odd(n-1,code)
}

void err panic workers() {
    apply(sched=Scheduler(threads=2)) {
        for code in 0..3 {
            a=spawn even(100000,code)
            second=spawn odd(100000,code)
            match await a { ok(v)=>print("even",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) panic(p)=>print(p) }
            match await second { ok(v)=>print("odd",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) panic(p)=>print(p) }
        }
    }
    for code in 0..3 {
        a=thread.start(even,100000,code)
        second=thread.start(odd,100000,code)
        match thread.join(a) { ok(v)=>print("even",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) }
        match thread.join(second) { ok(v)=>print("odd",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) }
    }
}
"""
        self.source(source + "workers()\n")
        self.outputs({0: 'even 20\nodd 10\nbad dynamic 1 1\nbad static 1\nwide 202 888\nwide 102 999\neven 23\nodd 13\n' * 2})
        self.identical_builds()
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_native_outcome_tail_begin:", listing)
        self.assertIn(b"\nrt_task_spawn_native_outcome_raw:", listing)
        self.assertIn(b"\nrt_thread_start_native_outcome_words:", listing)
        self.assertNotIn(b"\nrt_tail_begin:", listing)
        self.source(source + 'test "native sibling tail" (sched=Sim(threads=3)) { workers() }\n')
        self.assertIn(b"PASS native sibling tail", self.command("test").stdout)

    def test_sibling_tail_workers_keep_packed_list_outcomes_native(self):
        source = """#import <thread>
#from <sched> import Scheduler
struct Bad { str text; int code }
struct Wide { list(int) values; long n }
noinline int err(Bad | Wide | OutOfMemory) panic odd(int n, int code) {
    if n<=0 {
        if code==1 { return err(Bad("static",code)) }
        if code==2 { return err(Wide([1,2,code],999)) }
        return code+10
    }
    become even(n-1,code)
}
noinline int err(Bad | Wide | OutOfMemory) panic even(int n,int code) {
    if n<=0 {
        if code==1 { return err(Bad(f"dynamic {code}",code)) }
        if code==2 { return err(Wide([3,4,code],888)) }
        return code+20
    }
    become odd(n-1,code)
}

void err panic workers() {
    apply(sched=Scheduler(threads=2)) {
        for code in 0..3 {
            a=spawn even(100000,code)
            second=spawn odd(100000,code)
            match await a { ok(v)=>print("even",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) panic(p)=>print(p) }
            match await second { ok(v)=>print("odd",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) panic(p)=>print(p) }
        }
    }
    for code in 0..3 {
        a=thread.start(even,100000,code)
        second=thread.start(odd,100000,code)
        match thread.join(a) { ok(v)=>print("even",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) }
        match thread.join(second) { ok(v)=>print("odd",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) }
    }
}
"""
        self.source(source + "workers()\n")
        self.outputs({0: 'even 20\nodd 10\nbad dynamic 1 1\nbad static 1\nwide [3, 4, 2] 888\nwide [1, 2, 2] 999\neven 23\nodd 13\n' * 2})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertIn(b"\nrt_native_outcome_tail_begin:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_tail_begin:", listing)
        self.identical_builds()
        self.source(source + 'test "native sibling list" (cases=3,sched=Sim(threads=3)) { workers() }\n')
        self.assertIn(b"PASS native sibling list", self.command("test").stdout)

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

    def test_uncaught_failure_of_unbounded_recursion(self):
        source = """struct Deep { int n; str text }
noinline int err panic down(int n) {
    if n == 0 { return err(Deep(n, "bottom")) }
    if n == -7 { return n }
    return down(n - 1) + 1
}
"""
        self.source(source + "print(down(read_int(stdin)))\n")
        for depth in (0, 5, 500):
            self.uncaught(depth, "err at line 3: Deep {n=0, text=bottom}\n")
        self.uncaught(100000000, "panic at line 5: StackOverflow\n")
        self.outputs({-3: "-3\n"})
        self.source(source + """test "typed" { assert down(500) == 1 }
test "deep" { assert down(100000000) == 1 }
test "plain" { assert down(-3) == -3 }
""")
        result = self.command("test", status=1)
        self.assertEqual(result.stdout, b"FAIL typed\nFAIL deep\nPASS plain\n")
        self.assertEqual(result.stderr, b"err at line 3: Deep {n=0, text=bottom}\npanic at line 5: StackOverflow\n")

    def test_immutable_parameter_and_borrowed_producer_share_nominal_failure(self):
        self.source("""struct Bad { str name; int n }
noinline int err(Bad) check(str s, int n) {
    if n>0 { return err(Bad(s,n)) }
    return n
}
noinline int err(Bad | OutOfMemory) panic derived(str s, int n) {
    if n>0 { return err(Bad("prefix "+s,n)) }
    return n
}
match check("literal",1) { ok(v)=>print(v) err(Bad b)=>print(b.name,b.n) }
name = f"dynamic {read_int(stdin)}"
match derived(name,1) { ok(v)=>print(v) err(Bad b)=>print(b.name,b.n,name) err(e)=>print(e) panic(p)=>print(p) }
""")
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target, stdin=b'7\n').stdout, b'literal 1\nprefix dynamic 7 1 dynamic 7\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

    def test_taken_parameter_moves_explicit_copy_and_fresh_owner(self):
        self.source("""struct Bad { str name; int code }
noinline int err(Bad | OutOfMemory) check(str s, int n) {
    if n>0 { return err(Bad(s,n)) }
    return n
}
name = f"dynamic {read_int(stdin)}"
match check(copy(name),1) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.name,b.code,name)
    err(e)=>print(e)
}
match check(f"moved {read_int(stdin)}",1) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.name,b.code)
    err(e)=>print(e)
}
""")
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target, stdin=b'7\n8\n').stdout, b'dynamic 7 1 dynamic 7\nmoved 8 1\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

    def test_a_lone_taken_text_parameter_moves_its_owner(self):
        self.source("""struct Bad { str name; int code }
noinline int err(Bad | OutOfMemory) check(str s) {
    if s.len() > 3 { return err(Bad(s, 1)) }
    return s.len()
}
name = f"dynamic {read_int(stdin)}"
match check(copy(name)) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.name,b.code,name)
    err(e)=>print(e)
}
match check(copy("ab")) {
    ok(v)=>print(v)
    err(e)=>print(e)
}
match check(name.upper()) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.name)
    err(e)=>print(e)
}
""")
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target, stdin=b'7\n').stdout,
                                 b'dynamic 7 1 dynamic 7\n2\nDYNAMIC 7\n')
        self.identical_builds()

    def test_taken_parameter_keeps_owner_until_frame_entry_succeeds(self):
        self.source("""struct Bad { str name; int n }
noinline int err(Bad | OutOfMemory) panic check(str s,int n) stack(64) {
    if n>0 { return err(Bad(s,n)) }
    return n
}
int err panic run(int value) heap(32768) {
    name=f"original {value}"
    total=0
    for n in 0..2000 {
        match check(copy(name),n) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.name.len()
            err(e)=>total+=100
            panic(p)=>total+=name.len()
        }
    }
    print(total, name)
    return 0
}
print(run(read_int(stdin)))
""")
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target, stdin=b'9\n').stdout, b'20010 original 9\n0\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

    def test_taken_parameter_moves_last_use(self):
        self.source("""struct Bad { str name; int n }
noinline int err(Bad | OutOfMemory) check(str s,int n) {
    if n>0 { return err(Bad(s,n)) }
    return n
}
name=f"original {read_int(stdin)}"
match check(name,1) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.name,b.n)
    err(e)=>print(e)
}
""")
        for target in ("v1", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target=" + target, stdin=b'9\n').stdout, b'original 9 1\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

    def test_sibling_tail_transfers_two_private_text_arguments(self):
        source = """struct Bad { str a; str b; int n }
noinline int err(Bad | OutOfMemory) panic last(int n, str a, str b) stack(64) {
    if n > 0 { return err(Bad(a,b,n)) }
    return n
}
noinline int err(Bad | OutOfMemory) panic relay(int n) {
    become last(n, f"a{n}", f"b{n}")
}
int err panic run() heap(32768) {
    total=0
    for n in 0..2000 {
        match relay(n) {
            ok(v) => total+=v
            err(Bad b) => total+=b.a.len()+b.b.len()
            err(_) => total+=100
            panic(_) => total+=1
        }
    }
    return total
}
print(run())
"""
        for code, expected in ((source, b"2001\n"), (source.replace(" stack(64)", ""), b"17786\n")):
            self.source(code)
            for target in ("v1", "v3"):
                self.assertEqual(self.command("run", "--target=" + target).stdout, expected)
            listing = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(b"\nrt_native_text_outcome_tail_begin:", listing)
            self.assertNotIn(b"\nrt_tail_leave:", listing)
            self.assertNotIn(b"\nrt_copy:", listing)
            self.assertNotIn(b"\nrt_move_whole_text:", listing)
            self.identical_builds()

    def test_scalar_typed_tail_preserves_pinned_argument_values(self):
        source = """struct Bad { int n; str msg }
noinline int err(Bad | OutOfMemory) last(int n, int total) {
    if n > 3 { err(Bad(n, f"tail {total}")) }
    return total
}
noinline int err(Bad | OutOfMemory) panic run(int n) {
    arg0 int a = n + 1
    arg4 int b = n + 2
    arg5 int c = n + 3
    saved0 int d = n + 4
    saved1 int e = n + 5
    saved2 int f = n + 6
    saved3 int g = n + 7
    saved4 int h = n + 8
    temp0 int i = n + 9
    temp1 int j = n + 10
    ebp int k = n + 11
    become last(n, a+b+c+d+e+f+g+h+i+j+k)
}
n=read_int(stdin)
match run(n) { ok(v)=>print(v) err(Bad b)=>print(b.n,b.msg) err(e)=>print(e) panic(p)=>print(p) }
"""
        self.source(source)
        self.outputs({2: "88\n", 7: "7 tail 143\n"})
        self.assertIn(b"\nrt_native_outcome_tail_begin:", self.command("build", "--asm").stdout)
        self.identical_builds()
