import os
import subprocess

from support import CompilerCase


class Tasks(CompilerCase):
    square = "square(int n) { return n * n }\n"

    def test_scheduler_and_prefix_precedence(self):
        self.output("""
#from <sched> import Scheduler
fetch(str url) { return url + "!" }
apply (sched = Scheduler()) {
    a = spawn fetch("red")
    b = spawn fetch("blue")
    print(await a + await b)
}
""", "red!blue!\n")

    def test_mutating_task_requires_copy_of_live_dynamic_owner(self):
        source="""noinline int err(OutOfMemory) change(list(int) values) {
    values.append(9)
    return values.len()
}
noinline relay(list(int) values) {
    apply(sched=Scheduler()) {
        task=spawn change(values)
        return await task
    }
}
"""
        for worker in ("change","relay"):
            self.reject(source+f"""
apply(sched=Scheduler()) {{
    values=[1,2]
    task=spawn {worker}(values)
    print(await task,values)
}}
""","requires copy(argument)")
            self.output(source+f"""
apply(sched=Scheduler()) {{
    values=[1,2]
    task=spawn {worker}(copy(values))
    print(await task,values)
}}
""","3 [1, 2]\n")
            self.output(source+f"""
apply(sched=Scheduler()) {{
    values=[1,2]
    task=spawn {worker}(values)
    print(await task)
}}
""","3\n")
        self.output("""
noinline int read(list(int) values) { return values.len() }
apply(sched=Scheduler()) {
    values=[1,2]
    task=spawn read(values)
    print(await task,values)
}
""","2 [1, 2]\n")

    def test_qualified_scheduler(self):
        self.output("""
#import <sched> as tasks
combine(int x, int y = 5) { return x * 10 + y }
apply (sched = tasks.Scheduler(threads = 3)) {
    a = spawn combine(3, y = 7)
    print(await a + await spawn combine(4) * 2)
}
""", "127\n")

    def test_arguments_evaluated_once_at_spawn(self):
        self.output("""
observe(int x) { print("argument", x); return x }
work(int x, int y) { print("task"); return x * 10 + y }
apply (sched = Scheduler()) {
    v = 3
    a = spawn work(observe(v), observe(v + 1))
    v = 9
    print(v)
    print(await a)
}
""", "argument 3\nargument 4\n9\ntask\n34\n")

    def test_nested_tasks(self):
        self.output("""
step(int x) { return x + 1 }
sum(int x) {
    a = spawn step(x)
    b = spawn step(x + 1)
    return await b + await a
}
apply (sched = Scheduler(threads = 4)) {
    a = spawn sum(5)
    b = spawn sum(12)
    print(await a + await b)
}
""", "40\n")

    def test_dynamic_worker_count_and_move(self):
        self.output(self.square + """
run(int count) {
    apply (sched = Scheduler(threads = count)) {
        a = spawn square(count)
        b = a
        return await b
    }
}
print(run(1), run(3))
""", "1 9\n")

    def test_computed_scheduler_count_is_preserved_across_runtime_entry(self):
        self.output(self.square + """
noinline run(int count) {
    apply (sched = Scheduler(threads = count + 1)) {
        a = spawn square(count)
        return await a
    }
}
print(run(0), run(2))
match run(-1) {err(Denied _)=>print("denied")}
""", "0 4\ndenied\n")

    def test_native_scalar_task_packets_and_managed_fallback(self):
        program = """
noinline worker(int a,int b) { return a+b }
noinline managed(str value) { return value+"!" }
noinline broken(int n) { if n<0 {panic("bad")}; return n }
apply (sched=Scheduler(threads=WORKERS)) {
    text=spawn managed("value")
    a=spawn worker(3,4)
    b=spawn worker(7,8)
    print(await a,await text,await b)
    bad=spawn broken(-1)
    good=spawn broken(7)
    match await bad { panic(e)=>print(e) }
    print(await good)
}
"""
        for count in (1,3):
            self.source(program.replace("WORKERS",str(count)))
            self.assertEqual(self.command("run","--no-cache").stdout,b"7 value! 15\nbad\n7\n")
            listing=self.command("build","--asm","--no-cache","--target=x86-64-v3").stdout
            self.assertIn(b"<rt_task_spawn_word_raw>",listing)
            self.assertIn(b"<rt_task_await_word_raw>",listing)
            self.assertIn(b"<rt_task_spawn_mixed_raw>",listing)
            self.assertIn(b"<rt_task_await_mixed_raw>",listing)
            self.assertNotIn(b"<rt_task_spawn_mixed>",listing)
            self.assertNotIn(b"<rt_task_spawn>",listing)
            lower=self.command("lower").stdout
            self.assertIn(b"spawn task, scalar word packet, reason codes",lower)
            self.assertIn(b"spawn task, scalar word packet, custom reason storage",lower)
            self.assertIn(b"await task, scalar word result",lower)
            self.assertEqual(self.command("run", "--numa", "--no-cache").stdout,b"7 value! 15\nbad\n7\n")
        self.source("""
noinline worker(int a,int b) { return a+b }
print(worker(1,2))
apply (sched=Scheduler()) {
    a=spawn worker(3,4)
    b=spawn worker(7,8)
    print(await a,await b)
}
""")
        self.assertEqual(self.command("run").stdout,b"3\n7 15\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_task_spawn_word_raw>",asm)

    def test_scalar_task_reason_payload_is_selected_per_worker(self):
        program = """
noinline divide(int n,int d) { return floordiv(n,d) }
noinline inner(int n) { if n<0 {panic("worker detail")}; return n }
noinline relay(int n) { return inner(n) }
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn divide(1,0)
    b=spawn relay(-1)
    match await a { panic(e)=>print(e) }
    match await b { panic(e)=>print(e) }
}
"""
        for count in (1,3):
            self.source(program.replace("WORKERS",str(count)))
            expected=b"DivisionByZero\nworker detail\n"
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            listing=self.command("lower","--no-cache").stdout
            self.assertIn(b"spawn task, scalar word packet, reason codes",listing)
            self.assertIn(b"spawn task, scalar word packet, custom reason storage, static reason header",listing)
            asm=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_headers_raw>",asm)
            self.assertNotIn(b"<rt_task_spawn_words_raw>",asm)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)

    def test_scalar_task_reason_ownership_selects_transfer_storage(self):
        program = """
noinline literal(int n) { if n<0 {panic("static")}; return n }
noinline relay(int n) { return literal(n) }
noinline owned(int n) { if n<0 {panic("dynamic "+str(n))}; return n }
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn relay(-1)
    b=spawn owned(-2)
    match await a { panic(e)=>print(e) }
    match await b { panic(e)=>print(e) }
}
"""
        for count in (1,3):
            self.source(program.replace("WORKERS",str(count)))
            expected=b"static\ndynamic -2\n"
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            listing=self.command("lower","--no-cache").stdout
            self.assertIn(b"custom reason storage, static reason",listing)
            self.assertIn(b"custom reason storage, transferable reason",listing)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)

    def test_static_task_reason_header_preserves_whole_literal_length(self):
        source = """
noinline worker(int n) {
    text = "αβ" if n<0 else "γ"
    if n!=0 { panic(text) }
    return n
}
apply (sched=Scheduler(threads=3)) {
    a=spawn worker(-1)
    b=spawn worker(1)
    match await a { panic(e)=>print(e) }
    match await b { panic(e)=>print(e) }
}
"""
        self.source(source)
        self.assertEqual(self.command("run","--no-cache").stdout,"αβ\nγ\n".encode())
        self.assertIn(b"static reason header",self.command("lower","--no-cache").stdout)

    def test_scalar_task_reason_ownership_cache_transition(self):
        source = """
noinline worker(int n) { if n<0 {panic(MESSAGE)}; return n }
apply (sched=Scheduler(threads=3)) {
    a=spawn worker(-1)
    b=spawn worker(7)
    match await a { panic(e)=>print(e) }
    print(await b)
}
"""
        static = source.replace("MESSAGE", '"literal"')
        owned = source.replace("MESSAGE", '"owned "+str(n)')
        self.source(static)
        self.assertEqual(self.command("run").stdout,b"literal\n7\n")
        self.command("build")
        before=(self.work / "main").read_bytes()
        self.source(owned)
        self.assertEqual(self.command("run").stdout,b"owned -1\n7\n")
        self.command("build")
        warm=(self.work / "main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual((self.work / "main").read_bytes(),warm)
        self.source(static)
        self.assertEqual(self.command("run").stdout,b"literal\n7\n")
        self.command("build")
        self.assertEqual((self.work / "main").read_bytes(),before)

    def test_scalar_task_reason_layout_cache_transition(self):
        source = """
noinline detail(int n) { BODY }
noinline relay(int n) { return detail(n) }
apply (sched=Scheduler(threads=3)) {
    a=spawn relay(-1)
    b=spawn relay(7)
    match await a { panic(e)=>print(e); ok(v)=>print(v) }
    print(await b)
}
"""
        plain = source.replace("BODY", "return n")
        custom = source.replace("BODY", 'if n<0 {panic("worker detail")}; return n')
        self.source(plain)
        self.assertEqual(self.command("run").stdout,b"-1\n7\n")
        self.command("build")
        before=(self.work / "main").read_bytes()
        self.source(custom)
        self.assertEqual(self.command("run").stdout,b"worker detail\n7\n")
        self.command("build")
        warm=(self.work / "main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual((self.work / "main").read_bytes(),warm)
        self.source(plain)
        self.assertEqual(self.command("run").stdout,b"-1\n7\n")
        self.command("build")
        self.assertEqual((self.work / "main").read_bytes(),before)

    def test_scalar_only_scheduler_does_not_link_mixed_payloads(self):
        program = """
noinline sum(int a,int b) { return a+b }
noinline decimal(double a,double b) { return a+b }
noinline flag(bool value) { return !value }
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn sum(19,23)
    b=spawn decimal(1.5,2.25)
    c=spawn flag(false)
    moved=a
    print(await b,await moved,await c)
}
"""
        for count in (1,3):
            self.source(program.replace("WORKERS",str(count)))
            self.assertEqual(self.command("run","--no-cache").stdout,b"3.75 42 true\n")
            asm=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_codes_raw>",asm)
            self.assertNotIn(b"<rt_task_spawn_words_raw>",asm)
            self.assertIn(b"<rt_task_await_codes_raw>",asm)
            self.assertNotIn(b"<rt_task_await_words_raw>",asm)
            self.assertNotIn(b"<rt_task_spawn_codes_only>",asm)
            self.assertNotIn(b"<rt_task_spawn_words_only>",asm)
            self.assertNotIn(b"<rt_task_await_codes_only>",asm)
            self.assertNotIn(b"<rt_task_await_words_only>",asm)
            stack=self.command("stack","--no-cache").stdout.decode()
            frame=int(next(line.split()[2] for line in stack.splitlines() if line.startswith("main: frame ")))
            self.assertLessEqual(frame,400)
            self.assertNotIn(b"<rt_task_spawn_mixed>",asm)
            self.assertNotIn(b"<rt_task_await_mixed>",asm)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,b"3.75 42 true\n")

    def test_scalar_task_packet_cache_transition(self):
        source = """
noinline managed(str text) { return text + "!" }
noinline worker(int a,int b) { return a+b }
apply (sched=Scheduler()) {
    first=spawn managed("cache")
    second=spawn managed("again")
    START
    print(await first,await second)
    END
}
"""
        original = source.replace("START", "").replace("END", "")
        mixed = source.replace("START", "a=spawn worker(3,4); b=spawn worker(4,5)").replace("END", "print(await a,await b)")
        self.source(original)
        self.assertEqual(self.command("run").stdout,b"cache! again!\n")
        self.assertIn(b"<rt_task_spawn_managed_raw>",self.command("build","--asm").stdout)
        original_image=(self.work / "main").read_bytes()
        self.source(mixed)
        self.assertEqual(self.command("run").stdout,b"cache! again!\n7 9\n")
        listing=self.command("build","--asm").stdout
        self.assertIn(b"<rt_task_spawn_values_mixed_raw>",listing)
        self.assertIn(b"<rt_task_await_values_mixed_raw>",listing)
        self.assertNotIn(b"<rt_task_spawn_values_mixed>",listing)
        self.assertIn(b"<rt_task_spawn_values_word_raw>",listing)
        self.assertNotIn(b"<rt_task_spawn_mixed>",listing)
        self.assertNotIn(b"<rt_task_spawn_word_raw>",listing)
        warm=(self.work / "main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual((self.work / "main").read_bytes(),warm)
        self.source(original)
        self.assertEqual(self.command("run").stdout,b"cache! again!\n")
        self.command("build")
        self.assertEqual((self.work / "main").read_bytes(),original_image)

    def test_native_void_task_packets_have_no_result_payload(self):
        source = """
noinline worker(int n) {
    if n<0 { panic("bad void task") }
    assert n<100
}
noinline scalar(int n) { return n*2 }
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn worker(7)
    b=spawn scalar(9)
    await a
    print(await b)
    bad=spawn worker(-3)
    match await bad { panic(e)=>print(e) }
    spawn worker(0)
}
"""
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            expected = b"18\nbad void task\n"
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
            listing = self.command("lower","--no-cache").stdout
            self.assertIn(b"spawn task, native word packet, no result payload",listing)
            self.assertIn(b"await task, no result payload",listing)
            asm = self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_product_headers_raw>",asm)
            self.assertNotIn(b"<rt_task_spawn_managed_raw>",asm)
            self.assertNotIn(b"<rt_task_spawn_mixed_raw>",asm)
            self.assertEqual(self.command("run").stdout,expected)
        self.source(source.replace("WORKERS","3").replace("spawn worker(0)", "spawn worker(-1)"))
        failure = self.command("run","--no-cache",status=1)
        self.assertIn(b"bad void task",failure.stderr)

    def test_never_task_has_no_success_payload(self):
        source = """
noinline fail(int n) { panic("failure "+str(n)) }
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn fail(7)
    match await a { panic(e)=>print(e) }
    spawn fail(9)
}
"""
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            result=self.command("run","--no-cache",status=1)
            self.assertEqual(result.stdout,b"failure 7\n")
            self.assertIn(b"failure 9",result.stderr)
            listing=self.command("lower","--no-cache").stdout
            self.assertIn(b"spawn task, native word packet, no result payload",listing)

    def test_shared_task_and_thread_worker_uses_one_native_packet(self):
        self.source("""
struct Pair { int a; int b }
noinline worker(Pair p,int n) {return p.a+n,p.b+n}
apply (sched=Scheduler(threads=3)) {
    t=spawn worker(Pair(1,2),7)
    h=thread.start(worker,Pair(3,4),9)
    print(await t,join(h))
}
""")
        expected=b"(8, 9) (12, 13)\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"spawn task, native product word packet",report)
        self.assertIn(b"start OS thread, native handle, native word packet",report)
        self.assertIn(b"await task, native product word result",report)
        self.assertIn(b"join OS thread, native handle, native word packet",report)
        self.assertEqual(self.command("run").stdout,expected)

    def test_direct_task_and_thread_share_scalar_worker_packet(self):
        self.source("""
noinline worker(int n) {
    if n<0 {panic("bad")}
    return n*n
}
apply (sched=Scheduler(threads=3)) {
    t=spawn worker(7)
    h=thread.start(worker,9)
    print(worker(5),await t,join(h))
    match worker(-1) {panic(reason)=>print(reason)}
    t2=spawn worker(-2)
    match await t2 {panic(reason)=>print(reason)}
    h2=thread.start(worker,-3)
    match join(h2) {err(reason)=>print(reason)}
}
""")
        expected=b"25 49 81\nbad\nbad\nPanicked\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"spawn task, scalar word packet",report)
        self.assertIn(b"start OS thread, native handle, native word packet",report)
        self.assertIn(b"noinline worker, typed argument frame ABI",report)

    def test_static_text_worker_arguments_share_native_headers(self):
        source = """
noinline worker(str s,int n) {if n<0 {panic(s)}; return s.len()+n}
noinline width(utf16 s) {return s.len()}
apply (sched=Scheduler(threads=3)) {
    for i in 0..2 {
        name="alpha" if i==0 else "β"
        a=spawn worker(name,7)
        b=thread.start(worker,"beta",9)
        w=spawn width(utf16("𐐨"))
        print(worker("gamma",2),await a,join(b),await w)
    }
    bad=spawn worker("literal reason",-1)
    match await bad {panic(e)=>print(e)}
}
"""
        self.source(source)
        expected="7 12 13 2\n7 9 13 2\n7 9 13 2\nliteral reason\n".encode()
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"spawn task, scalar word packet",report)
        self.assertIn(b"static reason header",report)
        self.assertIn(b"start OS thread, native handle, native word packet",report)
        self.assertIn(b"static text headers",report)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_task_spawn_managed_raw>",asm)
        self.assertNotIn(b"\nrt_thread_start:",asm)
        dynamic=source.replace('name="alpha" if i==0 else "β"','name="alpha"+str(i) if i==0 else "β"')
        self.source(dynamic)
        self.assertEqual(self.command("run","--no-cache").stdout,expected.replace(b"7 12",b"7 13",1))
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"start OS thread, native handle\n",report)

    def test_static_worker_text_results_cross_all_entry_modes(self):
        source = """
noinline worker(int n) {return "alpha" if n==0 else "β"}
noinline identity(str s) {return s}
noinline wide() {return utf16("𐐨")}
noinline length(str s) {return s.len()}
apply (sched=Scheduler(threads=3)) {
    a=spawn worker(1)
    b=thread.start(worker,0)
    c=spawn identity("gamma")
    w=thread.start(wide)
    value=await a
    d=thread.start(length,value)
    print(value)
    print(join(d))
    print(join(b))
    print(await c)
    print(join(w))
    print(worker(1))
    print(identity("delta"))
}
"""
        expected="β\n2\nalpha\ngamma\n𐐨\nβ\ndelta\n".encode()
        self.source(source)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"await task, scalar word result, static text result header",report)
        self.assertIn(b"join OS thread, native handle, native word packet, static text result header",report)
        self.assertIn(b"start OS thread, native handle, native word packet, static text headers",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_task_spawn_managed_raw>",listing)
        self.assertNotIn(b"\nrt_thread_start:",listing)
        dynamic=source.replace('return "alpha" if n==0 else "β"','return "alpha"+str(n) if n==0 else "β"')
        self.source(dynamic)
        self.assertEqual(self.command("run","--no-cache").stdout,expected.replace(b"alpha",b"alpha0"))
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"start OS thread, native handle\n",report)

    def test_native_unique_text_task_results_and_drain(self):
        source = """
noinline worker(int n) {
    if n<0 {panic("bad")}
    return "value"+str(n)
}
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn worker(7)
    b=spawn worker(9)
    x=await a
    y=await b
    print(x,y)
    spawn worker(8)
    bad=spawn worker(-1)
    match await bad {panic(e)=>print(e)}
}
"""
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            expected=b"value7 value9\nbad\n"
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
            self.assertEqual(self.command("run").stdout,expected)
            report=self.command("lower","--no-cache").stdout
            self.assertIn(b"spawn task, native unique text result",report)
            self.assertIn(b"await task, native unique text result",report)
            asm=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_owned_text_raw>",asm)
            self.assertIn(b"<rt_task_await_unique_text_raw>",asm)
            self.assertNotIn(b"<rt_task_spawn_managed_raw>",asm)
        self.source("""
noinline worker(int n) {if n<0 {panic("bad")}; return "value"+str(n)}
apply (sched=Scheduler(threads=3)) {
    a=spawn worker(1)
    b=spawn worker(-2)
    c=spawn worker(3)
    x=await a
    print(x)
    print(await b)
    print(await c)
}
""")
        result=self.command("run","--no-cache",status=1)
        self.assertEqual(result.stdout,b"value1\n")
        self.assertIn(b"bad",result.stderr)

    def test_mixed_native_unique_text_and_scalar_task_results(self):
        source = """
noinline owned(int n) {return "value"+str(n)}
noinline scalar(int n) {return n*n}
noinline legacy(str s) {return s+"!"}
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn owned(7)
    b=spawn scalar(9)
    c=spawn legacy("x")
    x=await a
    print(x,await b,await c)
    spawn owned(13)
}
"""
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            expected=b"value7 81 x!\n"
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
            report=self.command("lower","--no-cache").stdout
            self.assertIn(b"spawn task, native unique text result",report)
            self.assertIn(b"spawn task, scalar word packet",report)
            asm=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_typed_word_raw>",asm)
            self.assertIn(b"<rt_task_await_typed_unique_text_raw>",asm)
            self.assertIn(b"<rt_task_spawn_typed_mixed_raw>",asm)
            self.assertIn(b"<rt_task_await_typed_word_raw>",asm)
        native = source.replace("WORKERS","3").replace('    c=spawn legacy("x")\n','').replace('print(x,await b,await c)','print(x,await b)')
        self.source(native)
        self.assertEqual(self.command("run","--no-cache").stdout,b"value7 81\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_task_spawn_word_typed_raw>",asm)
        self.assertIn(b"<rt_task_await_word_typed_unique_text_raw>",asm)
        self.assertNotIn(b"<rt_task_spawn_typed_mixed_raw>",asm)

    def test_owned_text_worker_shared_by_task_and_thread(self):
        self.source("""
noinline worker(int n) {return "value"+str(n)}
apply (sched=Scheduler(threads=3)) {
    a=spawn worker(7)
    b=thread.start(worker,9)
    x=await a
    y=join(b)
    print(x,y)
}
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"value7 value9\n")
        self.assertEqual(self.command("run","--numa","--no-cache").stdout,b"value7 value9\n")
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"spawn task, native unique text result",report)
        self.assertIn(b"join OS thread, native handle, native word packet, native unique text result",report)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"rt_thread_start_typed_words:",asm)
        self.assertIn(b"<rt_task_await_unique_text_raw>",asm)

    def test_native_product_argument_and_result_task_packets(self):
        source = """
struct Pair { int a; float b }
noinline work(Pair p,int d) {
    if d<0 { panic("bad product") }
    return p.a+d,p.b*2.0,true,d,9
}
noinline scalar(int x) { return x*x }
apply (sched=Scheduler(threads=WORKERS)) {
    a=spawn work(Pair(3,1.25),4)
    b=spawn work(Pair(7,2.5),8)
    c=spawn scalar(6)
    bad=spawn work(Pair(1,1.0),-1)
    print(await a,await c,await b)
    match await bad { panic(reason)=>print(reason) }
}
"""
        expected = b"(7, 2.5, true, 4, 9) 36 (15, 5.0, true, 8, 9)\nbad product\n"
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            listing=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_product_headers_raw>",listing)
            self.assertIn(b"<rt_task_await_product_headers_packet_raw>",listing)
            self.assertIn(b"<rt_task_await_product_headers_word_raw>",listing)
            self.assertNotIn(b"<rt_task_spawn_managed_raw>",listing)
            self.assertNotIn(b"<rt_task_spawn_mixed_raw>",listing)
            self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        mixed = source.replace("WORKERS","3").replace("apply (sched", 'noinline managed(str s) { return s+"!" }\napply (sched')
        self.source(mixed.replace("print(await a,await c,await b)", 'd=spawn managed("x"); print(await a,await c,await b,await d)'))
        self.assertEqual(self.command("run","--no-cache").stdout,
                         b"(7, 2.5, true, 4, 9) 36 (15, 5.0, true, 8, 9) x!\nbad product\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_task_spawn_word_raw>",listing)
        self.assertIn(b"<rt_task_await_packet_raw>",listing)
        self.assertIn(b"<rt_task_spawn_mixed_raw>",listing)

    def test_specialization_and_tuple_results(self):
        self.output("""
identity(x) { return x }
work(int x) { return x, "v" + str(x), [x, x + 2] }
apply (sched = Scheduler(threads = 4)) {
    a = spawn identity("string" + "s")
    b = spawn work(5)
    c = spawn identity(7)
    x, y, z = await b
    print(await c, x, y, z, await a)
}
""", "7 5 v5 [5, 7] strings\n")

    def test_independent_shared_values(self):
        self.output("""
struct Data { str name; list(int) scores }
revise(Data v) {
    v.scores.append(5)
    v.name = v.name + "!"
    return v
}
apply (sched = Scheduler(threads = 4)) {
    for i in 0..2000 {
        x = Data("joe", [i])
        a = spawn revise(x)
        b = spawn revise(x)
        x.scores[0] = 4
        y = await a
        z = await b
        assert y.name == "joe!" && z.name == "joe!"
        assert y.scores[0] == i && z.scores[0] == i
        assert x.scores[0] == 4 && x.scores.len() == 1
        y.scores[1] = 17
        assert z.scores[1] == 5
    }
}
""", "")

    def test_task_owns_local_storage(self):
        self.output("""
read(list(int) xs) { print(xs) }
enqueue(int n) {
    int xs[3] = [n, n+1, n+2]
    spawn read(xs[:])
}
apply (sched = Scheduler()) {
    enqueue(1)
    enqueue(9)
}
""", '[1, 2, 3]\n[9, 10, 11]\n')

    def test_task_can_own_an_arena(self):
        self.output("""
process(int n) {
    apply (alloc = arena) {
        items = [n, n + 1]
        items.append(n + 2)
        return items[2]
    }
}
apply (sched = Scheduler(threads = 3)) {
    a = spawn process(9)
    print(await a)
}
""", "11\n")

    def test_spawn_context_and_specialization(self):
        self.output("""
#from <stdlib> import rand
read() { return rand() }
work() {
    a = spawn read()
    apply (rand = () { return 7 }) { return await a }
}
apply (sched = Scheduler(threads = 4), rand = () { return 41 }) {
    a = spawn read()
    b = spawn work()
    apply (rand = () { return 13 }) {
        c = spawn read()
        print(await a, await b, await c)
    }
}
""", "41 41 13\n")

    def test_nested_schedulers(self):
        self.output("""
log(int x) { print(x) }
apply (sched = Scheduler()) {
    spawn log(3)
    apply (sched = Scheduler()) {
        spawn log(2)
        print(1)
    }
}
print(4)
""", "1\n2\n3\n4\n")

    def test_scope_completion_on_return_break_and_continue(self):
        self.output("""
log(int x) { print(x) }
run() {
    for i in 0..20 {
        apply (sched = Scheduler()) {
            spawn log(i)
            if i < 2 { continue }
            break
        }
    }
    apply (sched = Scheduler()) { spawn log(3); return 4 }
}
print(run())
""", "0\n1\n2\n3\n4\n")

    def test_bounded_worker_pool(self):
        self.output(self.square + """
apply (sched = Scheduler(threads = 4)) {
    for i in 0..25000 { spawn square(i) }
}
print("done")
""", "done\n")

    def test_await_void(self):
        self.output("""
log() { print("ready") }
apply (sched = Scheduler()) {
    a = spawn log()
    await a
    print("done")
}
""", "ready\ndone\n")

    def test_match_await_error_and_reuse(self):
        self.output("""
worker(str msg) {
    if msg.len() > 2 { err(msg + " failed") }
    return 12
}
apply (sched = Scheduler(threads = 3)) {
    a = spawn worker("load")
    match await a { err(reason) => { print(reason) } }
    b = spawn worker("ok")
    print(await b)
}
""", "load failed\n12\n")

    def test_native_typed_await_preserves_nominal_fields_and_success(self):
        source = """
struct Bad { int code }
struct Other { int code }
struct Wide { int64 code; int64 extra }
noinline worker(int n) {
    if n<0 {return err(Bad(n))}
    if n==0 {return err(Other(17))}
    if n==1 {return panic(Wide(5,123456789))}
    return n+1
}
apply(sched=Scheduler(threads=WORKERS)) {
    for n in [-3,0,1,4] {
        a=spawn worker(n)
        match await a {
            ok(v)=>print(v)
            err(Bad b)=>print("bad",b.code)
            err(Other o)=>print("other",o.code)
            panic(Wide w)=>print("wide",w.code,w.extra)
        }
    }
}
"""
        for workers in (1, 3):
            with self.subTest(workers=workers):
                self.source(source.replace("WORKERS", str(workers)))
                for flags in ((), ("--no-cache",)):
                    self.assertEqual(self.command("run", *flags).stdout, b"bad -3\nother 17\nwide 5 123456789\n5\n")
                listing = self.command("build", "--asm", "--no-cache").stdout
                check=self.assertNotIn if workers==1 else self.assertIn
                check(b"<rt_task_spawn_native_outcome_raw>", listing)
                check(b"<rt_task_await_native_outcome_raw>", listing)
        self.source(source.replace("WORKERS", "3").replace('    if n==1 {return panic(Wide(5,123456789))}\n', ''))
        self.assertEqual(self.command("run").stdout, b"bad -3\nother 17\n2\n5\n")

    def test_native_owned_string_fields_in_nominal_task_outcomes(self):
        source = """struct First { str message; int code }
struct Second { str message; int code }
noinline worker(int n) {
    if n<0 { return err(First(str(n), n)) }
    if n==0 { return err(Second(str(n), 42)) }
    return n
}
apply(sched=Scheduler(threads=WORKERS)) {
    for n in [-3,0,9] {
        a=spawn worker(n)
        match await a {
            ok(v)=>print(v)
            err(First f)=>print(f.message,f.code)
            err(Second f)=>print(f.message,f.code)
            err(_)=>print("other")
        }
    }
}
"""
        for workers in (1, 3):
            self.source(source.replace("WORKERS", str(workers)))
            self.assertEqual(self.command("run").stdout, b"-3 -3\n0 42\n9\n")
            listing = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(b"<rt_unique_format_whole_integer>", listing)
            self.assertIn(b"<rt_native_outcome_take_text>", listing)
            self.assertIn(b"<rt_move_unique_whole_text>", listing)
            self.assertIn(b"<rt_release_reason_native_only>", listing)
        self.source(source.replace("WORKERS", "3").replace("err(First f)=>print(f.message,f.code)",
                        'err(First _)=>print("discard")'))
        self.assertEqual(self.command("run").stdout, b"discard\n0 42\n9\n")
        self.source(source.replace("WORKERS", "3").replace("[-3,0,9]", "-500..500"))
        result = self.command("run")
        expected = [f"{n} {n}" if n<0 else "0 42" if n==0 else str(n) for n in range(-500,501)]
        self.assertEqual(result.stdout.decode().splitlines(), expected)
        self.assertEqual(result.stderr, b"")

    def test_native_owned_outcome_text_producers_and_reforwarding(self):
        source = """struct Bad { str message; int code }
noinline worker(int n) {
    if n<0 { text=str(n)+"tail"; return err(Bad(copy(text[:2]),n)) }
    if n==0 { return err(Bad(copy("hello"),42)) }
    if n==1 { return err(Bad(f"error {n}",43)) }
    if n==2 { return err(Bad("failure "+str(n),44)) }
    return n
}
noinline forward(int n) {
    match worker(n) {
        ok(v)=>{return v}
        err(Bad b)=>{return err(b)}
    }
}
apply(sched=Scheduler(threads=3)) {
    for n in [-3,0,1,2,9] {
        a=spawn forward(n)
        match await a {ok(v)=>print(v) err(Bad b)=>print(b.message,b.code) err(_)=>print("other")}
    }
}
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"-3 -3\nhello 42\nerror 1 43\nfailure 2 44\n9\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_unique_clone_native_text>", listing)
        self.assertIn(b"<rt_native_outcome_take_text>", listing)
        self.assertIn(b"<rt_unique_format_native_parts_plain>", listing)

    def test_native_owned_utf16_outcome_fields(self):
        source = """struct Bad { utf16 message; int code }
noinline worker(int n) {
    if n<0 { return err(Bad(utf16("😀 "+str(n)),n)) }
    if n==0 {return err(Bad(copy(utf16("é𐐨")),42))}
    return n
}
apply(sched=Scheduler(threads=3)) {
    for n in [-3,0,9] {
        a=spawn worker(n)
        match await a {ok(v)=>print(v) err(Bad b)=>print(b.message,b.code) err(_)=>print("other")}
    }
}
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, "😀 -3 -3\né𐐨 42\n9\n".encode())
        self.source(source[:source.index("apply(sched=")] + "print(worker(read_int(stdin)))\n")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, "err at line 3: Bad {message=😀 -3, code=-3}\n".encode())

    def test_native_static_outcome_fields_survive_nominal_forwarding(self):
        source = """struct First {str message; int code}
struct Second {str message; int code}
noinline worker(int n) {
    if n<0 {return err(First("negative",n))}
    if n==0 {return err(Second("zero",42))}
    return n
}
noinline forward(int n) {
    match worker(n) {ok(v)=>{return v} err(First b)=>{return err(b)} err(Second b)=>{return err(b)}}
}
apply(sched=Scheduler(threads=WORKERS)) {
    for n in [-3,0,9] {
        a=spawn forward(n)
        match await a {
            ok(v)=>print(v)
            err(First b)=>print(b.message,b.code)
            err(Second b)=>print(b.message,b.code)
        }
    }
}
"""
        for workers in (1, 3):
            self.source(source.replace("WORKERS", str(workers)))
            self.assertEqual(self.command("run").stdout, b"negative -3\nzero 42\n9\n")
            listing = self.command("build", "--asm", "--no-cache").stdout
            self.assertTrue(b"<rt_release_reason_code>" in listing)
            self.assertFalse(b"<rt_native_outcome_take_text>" in listing)
            self.assertFalse(b"<rt_unique_format_whole_integer>" in listing)
            self.assertFalse(b"<rt_move_unique_whole_text>" in listing)

    def test_native_static_single_string_outcome_uses_register_payload(self):
        self.source("""struct Bad {str message}
noinline worker(int n) {
    if n<0 {return err(Bad("negative"))}
    return n
}
apply(sched=Scheduler(threads=3)) {
    for n in [-3,9] {
        a=spawn worker(n)
        match await a {ok(v)=>print(v) err(Bad b)=>print(b.message)}
    }
}
""")
        self.assertEqual(self.command("run").stdout, b"negative\n9\n")
        layout = self.command("layout").stdout
        self.assertIn(b"native register tag and payload", layout)
        self.assertIn(b"8 payload bytes", layout)

    def test_native_outcome_static_and_unique_fields_are_independent(self):
        source = """struct Bad { str label; int code; str message; utf16 wide }
noinline worker(int n) {
    if n<0 { return err(Bad("negative",n,str(n),utf16("😀"))) }
    if n==0 { return err(Bad("zero",42,copy("detail"),utf16("é𐐨"))) }
    return n
}
noinline forward(int n) {
    match worker(n) {ok(v)=>{return v} err(Bad b)=>{return err(b)}}
}
apply(sched=Scheduler(threads=3)) {
    for n in [-3,0,9] {
        a=spawn forward(n)
        match await a {ok(v)=>print(v) err(Bad b)=>print(b.label,b.code,b.message,b.wide) err(_)=>print("other")}
    }
}
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, "negative -3 -3 😀\nzero 42 detail é𐐨\n9\n".encode())
        self.source(source[:source.index("apply(sched=")] + "print(forward(read_int(stdin)))\n")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, "err at line 8: Bad {label=negative, code=-3, message=-3, wide=😀}\n".encode())

    def test_native_owned_scalar_list_outcome_fields(self):
        source = """struct Bad {list(int) data;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([n,n+1,n+2],n))}
    return n
}
apply(sched=Scheduler(threads=WORKERS)) {
    for n in [-3,9] {
        a=spawn worker(n)
        match await a {
            ok(v)=>print(v)
            err(Bad b)=>print(sum(b.data),b.data[0],b.data.len(),b.code)
            err(_)=>print("other")
        }
    }
}
"""
        for workers in (1, 3):
            self.source(source.replace("WORKERS", str(workers)))
            self.assertEqual(self.command("run").stdout, b"-6 -3 3 -3\n9\n")
            listing = self.command("build", "--asm", "--no-cache").stdout
            for helper in (b"<rt_new_unique_packed>", b"<rt_move_unique_packed>",
                           b"<rt_native_outcome_take_list>", b"<rt_drop_unique_packed>"):
                self.assertIn(helper, listing)
        self.source(source.replace("WORKERS", "3").replace("err(Bad b)=>print(sum(b.data),b.data[0],b.data.len(),b.code)",
                        'err(Bad _)=>print("discarded")'))
        self.assertEqual(self.command("run").stdout, b"discarded\n9\n")
        self.source(source[:source.index("apply(sched=")] + "print(worker(read_int(stdin)))\n")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, b"err at line 3: Bad {data=[-3, -2, -1], code=-3}\n")

    def test_native_string_list_outcomes_move_and_borrow_headers(self):
        source = """struct Bad {list(str) names;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([str(n),str(n+1)],n))}
    return n
}
noinline forward(int n) {
    match worker(n) {ok(v)=>return v err(Bad b)=>return err(b) err(_)=>return 0}
}
apply(sched=Scheduler(threads=WORKERS)) {
    for n in [-3,9] {
        let a=spawn forward(n)
        match await a {
            ok(v)=>print(v)
            err(Bad b)=>{let code=b.code;mut xs=b.names;xs.append(str(code+2));print(xs[0],xs[1],xs[2],xs.len(),code)}
            err(_)=>print("other")
        }
    }
}
"""
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            self.assertEqual(self.command("run").stdout,b"-3 -2 -1 3 -3\n9\n")
            asm=self.command("build","--asm","--no-cache").stdout
            for helper in (b"<rt_new_header_list>",b"<rt_push_header_list>",b"<rt_native_outcome_take_header_list>",
                           b"<rt_move_header_list>",b"<rt_release_reason_header_native_only>"):
                self.assertIn(helper,asm)
        self.source(source[:source.index("noinline forward")]+"print(worker(-3))\n")
        self.assertEqual(self.command("run",status=1).stderr,b"err at line 3: Bad {names=[-3, -2], code=-3}\n")

    def test_native_string_list_explicit_clone_into_outcome(self):
        self.source("""struct Bad {list(str) names;int code}
noinline worker(int n) {
    mut xs=[str(n),str(n+1)]
    let copied=copy(xs)
    xs[0]=str(n+9)
    print(xs[0],xs.len())
    return err(Bad(copied,n))
}
match worker(-3) {ok(_)=>print("ok") err(Bad b)=>print(b.names[0],b.names[1],b.code) err(_)=>print("other")}
""")
        self.assertEqual(self.command("run").stdout,b"6 2\n-3 -2 -3\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_clone_header_list>",asm)
        self.assertNotIn(b"<rt_clone>",asm)

    def test_native_static_header_list_explicit_clone_into_outcome(self):
        self.source("""struct Bad {list(utf16) names;int code}
noinline worker(int n) {
    mut xs=[utf16("😀"),utf16("é")]
    let copied=copy(xs)
    xs[0]=utf16("new")
    print(xs[0],xs.len())
    return err(Bad(copied,n))
}
match worker(-3) {ok(_)=>print("ok") err(Bad b)=>print(b.names[0],b.names[1],b.code) err(_)=>print("other")}
""")
        self.assertEqual(self.command("run").stdout,"new 2\n😀 é -3\n".encode())
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_clone_unique_packed>",asm)
        self.assertNotIn(b"<rt_clone>",asm)

    def test_native_static_wide_string_list_outcome(self):
        source = """struct Bad {list(utf16) names;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([utf16("😀"),utf16("é𐐨")],n))}
    return n
}
apply(sched=Scheduler(threads=3)) {
    a=spawn worker(-3)
    match await a {ok(v)=>print(v) err(Bad b)=>print(b.names[0],b.names[1],b.names.len(),b.code) err(_)=>print("other")}
}
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,"😀 é𐐨 2 -3\n".encode())
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_native_outcome_take_list>",asm)
        self.assertNotIn(b"<rt_native_outcome_take_header_list>",asm)
        self.source(source[:source.index("apply(sched=")]+"print(worker(-3))\n")
        self.assertEqual(self.command("run",status=1).stderr,"err at line 3: Bad {names=[😀, é𐐨], code=-3}\n".encode())

    def test_native_string_list_secondary_and_discard(self):
        self.source("""struct Bad {list(str) names;int code}
struct Panic {list(utf16) names;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([str(n),str(n+1)],n))}
    return panic(Panic([utf16("é"),utf16("😀")],42))
}
apply(sched=Scheduler(threads=3)) {
    spawn worker(-3)
    spawn worker(-4)
    spawn worker(0)
}
""")
        result=self.command("run",status=1)
        self.assertEqual(result.stderr,"panic at line 5: Panic {names=[é, 😀], code=42}\n"
                         "secondary err at line 4: Bad {names=[-3, -2], code=-3}\n"
                         "additional cleanup failures\n".encode())

    def test_native_string_list_outcome_does_not_hide_mixed_lifetimes(self):
        self.source("""struct Bad {list(str) names;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([str(n)],n))}
    if n==0 {return err(Bad(["static"],n))}
    return n
}
print(worker(read_int(stdin)))
""")
        self.assertIn(b"incompatible or unproven string lifetimes",self.command("build",status=1).stderr)

    def test_native_nested_list_failure_moves_and_drops_inner_cells(self):
        source = """struct Bad {list(list(int)) numbers;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([[n,n+1],[n+2,n+3]],n))}
    return n
}
noinline forward(int n) {
    match worker(n) {ok(v)=>return v err(Bad b)=>return err(b) err(_)=>return 0}
}
apply(sched=Scheduler(threads=WORKERS)) {
    let a=spawn forward(-3)
    match await a {
        ok(v)=>print(v)
        err(Bad b)=>{let code=b.code;mut xs=b.numbers;xs.append([7,8]);print(sum(xs[0]),sum(xs[2]),xs.len(),code)}
        err(_)=>print("other")
    }
}
"""
        for workers in (1,3):
            self.source(source.replace("WORKERS",str(workers)))
            self.assertEqual(self.command("run").stdout,b"-5 15 3 -3\n")
            listing=self.command("build","--asm","--no-cache").stdout
            for helper in (b"<rt_new_nested_list>",b"<rt_push_nested_list>",b"<rt_native_outcome_take_nested_list>",b"<rt_move_nested_list>"):
                self.assertIn(helper,listing)
        self.source(source[:source.index("noinline forward")]+"print(worker(-3))\n")
        result=self.command("run",status=1)
        self.assertEqual(result.stderr,b"err at line 3: Bad {numbers=[[-3, -2], [-1, 0]], code=-3}\n")

    def test_native_nested_list_explicit_copy_into_outcome(self):
        self.source("""struct Bad {list(list(int)) numbers;str message}
noinline worker(int n) {
    mut xs=[[n,n+1],[n+2]]
    let copied=copy(xs)
    xs[0]=[7]
    print(xs[0][0])
    return err(Bad(copied,f"at {n}"))
}
match worker(-3) {
    ok(_)=>print("ok")
    err(Bad b)=>print(sum(b.numbers[0]),sum(b.numbers[1]),b.message)
    err(_)=>print("other")
}
""")
        self.assertEqual(self.command("run").stdout,b"7\n-5 -1 at -3\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_clone_nested_list>",asm)
        self.assertIn(b"<rt_native_outcome_take_nested_list>",asm)

    def test_native_nested_list_primary_secondary_and_discard(self):
        self.source("""struct Bad {list(list(int)) numbers;int code}
struct Panic {list(list(int)) numbers;int code}
noinline worker(int n) {
    if n<0 {return err(Bad([[n,n+1],[n+2]],n))}
    return panic(Panic([[n,n+1],[n+2]],42))
}
apply(sched=Scheduler(threads=3)) {
    spawn worker(-3)
    spawn worker(-4)
    spawn worker(0)
}
""")
        failure=self.command("run",status=1)
        self.assertEqual(failure.stderr,b"panic at line 5: Panic {numbers=[[0, 1], [2]], code=42}\n"
                         b"secondary err at line 4: Bad {numbers=[[-3, -2], [-1]], code=-3}\n"
                         b"additional cleanup failures\n")

    def test_native_owned_list_outcome_copy_and_mutation(self):
        self.source("""struct Bad {list(int) data;int code}
noinline worker(int n) {
    if n<0 {
        let xs=[n,n+1]
        return err(Bad(copy(xs),n))
    }
    return n
}
apply(sched=Scheduler(threads=3)) {
    let a=spawn worker(-3)
    match await a {
        ok(v)=>print(v)
        err(Bad b)=>{let code=b.code;mut xs=b.data; xs.append(7); print(sum(xs),xs.len(),code)}
        err(_)=>print("other")
    }
}
""")
        self.assertEqual(self.command("run").stdout, b"2 3 -3\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_clone_unique_packed>", listing)

    def test_native_owned_list_fields_in_secondary_diagnostics(self):
        self.source("""struct Bad {list(int) data; int code}
struct Panic {list(int) data; int code}
noinline worker(int n) {
    if n<0 {return err(Bad([n,n+1],n))}
    return panic(Panic([n,n+1],42))
}
apply(sched=Scheduler(threads=3)) {
    spawn worker(-3)
    spawn worker(-4)
    spawn worker(0)
}
""")
        failure = self.command("run", status=1)
        self.assertEqual(failure.stderr, b"panic at line 5: Panic {data=[0, 1], code=42}\n"
                         b"secondary err at line 4: Bad {data=[-3, -2], code=-3}\n"
                         b"additional cleanup failures\n")

    def test_native_owned_outcome_secondary_and_discarded_cleanup(self):
        self.source("""struct First { str message; int code }
struct Second { int code; str message }
noinline worker(int n) {
    if n<0 {return err(First(str(n),n))}
    if n==0 {return panic(Second(42,str(n)))}
    return n
}
noinline attempt(int n) {
    apply(sched=Scheduler(threads=3)) {
        spawn worker(n)
        spawn worker(n-1)
        spawn worker(0)
    }
}
attempt(read_int(stdin))
""")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, b"panic at line 5: Second {code=42, message=0}\n"
                         b"secondary err at line 4: First {message=-3, code=-3}\n"
                         b"additional cleanup failures\n")

    def test_native_unhandled_await_reports_exact_worker_origin(self):
        self.source("""struct Bad { int code }
noinline worker(int n) { if n<0 {return err(Bad(n))}; return n }
apply(sched=Scheduler(threads=3)) {
    a=spawn worker(-7)
    print(await a)
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertEqual(result.stderr, b"err at line 2: Bad {code=-7}\n")

    def test_native_typed_orphan_promotion_and_secondary_through_call(self):
        source = """struct Bad { int code }
struct Other { int code }
struct Wide { int64 code; int64 extra }
noinline first(int n) { return err(Bad(n)) }
noinline second(int n) { return panic(Wide(n,42)) }
noinline third(int n) { return err(Other(n)) }
last() { print("finished") }
noinline collect(int n) {
    apply(sched=Scheduler(threads=WORKERS)) {
        spawn first(n)
        spawn third(n+3)
        spawn second(n+2)
        spawn last()
    }
}
collect(7)
"""
        for workers in (1, 3):
            self.source(source.replace("WORKERS", str(workers)))
            result = self.command("run", status=1)
            self.assertEqual(result.stdout, b"finished\n")
            self.assertEqual(result.stderr, b"panic at line 5: Wide {code=9, extra=42}\n"
                             b"secondary err at line 4: Bad {code=7}\nadditional cleanup failures\n")

    def test_native_typed_orphan_during_guaranteed_parent_failure(self):
        self.source("""struct Bad { int code }
noinline first(int n) { return err(Bad(n)) }
void err(OutOfMemory | Denied) panic main() {
    apply(sched=Scheduler(threads=3)) {
        spawn first(7)
        panic("parent")
    }
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stderr, b"panic at line 6: parent\nsecondary err at line 2: Bad {code=7}\n")
        self.source("""struct First { int code }
struct Second { int64 code; int64 extra }
noinline child(int n) { return panic(Second(n,42)) }
apply(sched=Scheduler(threads=3)) {
    spawn child(9)
    err(First(17))
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stderr, b"panic at line 3: Second {code=9, extra=42}\n"
                         b"secondary err at line 6: First {code=17}\n")

    def test_native_typed_nested_task_completion_and_propagation(self):
        source = """struct Bad { int code }
noinline child(int n) { if n<0 { return err(Bad(n)) }; return n }
noinline worker(int n) { CHILD }
apply(sched=Scheduler(threads=3)) {
    for n in [-2,4] {
        a=spawn worker(n)
        match await a { ok(v)=>print(v) err(Bad b)=>print("child",b.code) }
    }
}
"""
        for body, expected in (("spawn child(n); return n+1", b"child -2\n5\n"),
                               ("a=spawn child(n); return await a", b"child -2\n4\n")):
            self.source(source.replace("CHILD", body))
            self.assertEqual(self.command("run", "--no-cache").stdout, expected)
            self.assertEqual(self.command("run").stdout, expected)

    def test_a_block_that_only_fails_still_declares_what_its_tasks_panic_with(self):
        program = """worker(int d) {
    if d == 7 { panic("seven") }
    return d
}
noinline ROW step(int d) {
    apply (sched = Scheduler(threads = 2)) {
        BODY
        return err("late")
    }
}
for d in 6..7 {
    match step(d) {
        ok(v) => print("ok", v)
        err(e) => print("err", e)
        PANIC
    }
}
"""
        leave = """noinline int err leave(int d) {
    let t = spawn worker(d)
    err("early")
}
"""
        handled = 'panic(p) => print("panic", p)'
        for text, body, failure in ((program, "spawn worker(d)", "late"), (leave + program, "_ = leave(d)", "early")):
            with self.subTest(body=body):
                source = text.replace("BODY", body)
                self.reject(source.replace("ROW", "int err").replace("PANIC", ""),
                            "'step' can propagate an undeclared outcome, add 'panic'")
                source, output = source.replace("PANIC", handled), f"err {failure}\npanic seven\n"
                self.output(source.replace("ROW", "int err panic"), output)
                self.output(source.replace("ROW ", "").replace('ok(v) => print("ok", v)', ""), output)
        # A worker that cannot panic leaves the declared row as it is.
        self.output(program.replace("BODY", "spawn worker(d)").replace('panic("seven")', 'err("seven")')
                    .replace("ROW", "int err").replace("PANIC", ""), "err late\nerr late\n")

    def test_native_typed_and_legacy_reason_arms(self):
        source = """struct Bad { int code }
noinline worker(int n) {
    if n<0 {return err(Bad(n))}
    if n==0 {return err("legacy")}
    return n
}
apply(sched=Scheduler(threads=3)) {
    for n in [-3,0,7] {
        a=spawn worker(n)
        match await a {
            ok(v)=>print(v)
            err(Bad b)=>print(b.code)
            err(reason)=>print(reason)
        }
    }
}
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"-3\nlegacy\n7\n")
        (self.work / "main").unlink(missing_ok=True)
        self.source(source.replace("            err(Bad b)=>print(b.code)\n", ""))
        self.assertEqual(self.command("run").stdout, b"Bad(code=-3)\nlegacy\n7\n")

    def test_native_typed_nested_secondary_and_root_success(self):
        self.source("""struct Bad { int code }
struct Wide { int64 code; int64 extra }
noinline first(int n) { return err(Bad(n)) }
noinline second(int n) { return panic(Wide(n,42)) }
noinline worker(int n) { spawn first(n); spawn second(n+2); return 7 }
apply(sched=Scheduler(threads=3)) {
    a=spawn worker(7)
    print(await a)
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stderr, b"panic at line 4: Wide {code=9, extra=42}\n"
                         b"secondary err at line 3: Bad {code=7}\n")
        self.source("""struct Bad { int code }
noinline worker(int n) { if n<0 {return err(Bad(n))}; return n }
int err main() {
    apply(sched=Scheduler(threads=3)) {
        a=spawn worker(-3)
        match await a { ok(v)=>print(v) err(Bad b)=>print(b.code) }
    }
    return 7
}
""")
        result = self.command("run", status=7)
        self.assertEqual(result.stdout, b"-3\n")
        self.assertEqual(result.stderr, b"")

    def test_native_typed_failure_destroyer_inside_worker(self):
        source = """linear(close,fail=rollback) struct Ticket {int id}
close(Ticket t) { _=destruct t }
struct Cleanup {int code}
rollback(Ticket t) {id=destruct t;panic(Cleanup(id))}
struct Bad {int code}
noinline worker(int n) {
    t=Ticket(n)
    if n<0 {return err(Bad(n))}
    close(t)
    return n
}
apply(sched=Scheduler(threads=WORKERS)) {
    for n in [-3,7] {
        a=spawn worker(n)
        match await a {ok(v)=>print(v) panic(Cleanup c)=>print(c.code) err(Bad b)=>print("bad",b.code)}
    }
}
"""
        for workers in (1, 3):
            self.source(source.replace("WORKERS", str(workers)))
            self.assertEqual(self.command("run").stdout, b"-3\n7\n")
            self.assertEqual(self.command("run", "--no-cache").stdout, b"-3\n7\n")
            listing = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(b"<rt_task_spawn_native_outcome_raw>", listing)
            self.assertIn(b"<rt_native_diagnostics_transfer>", listing)
        self.source(source[:source.index("apply(sched=")] + """apply(sched=Scheduler(threads=3)) {
    a=spawn worker(-3)
    print(await a)
}
""")
        failure = self.command("run", status=1)
        self.assertEqual(failure.stderr, b"panic at line 4: Cleanup {code=-3}\n"
                         b"secondary err at line 8: Bad {code=-3}\n")

    def test_native_typed_await_with_fallible_linear_cleanup(self):
        source = """linear(close,fail=rollback) struct Ticket { int id }
close(Ticket t) { _ = destruct t }
rollback(Ticket t) { _ = destruct t; panic("cleanup") }
struct Bad { int code }
noinline worker(int n) {if n<0 {return err(Bad(n))};if n==0 {return panic(Bad(42))};return n}
linear(close_quiet,fail=rollback_quiet) struct Quiet { int id }
close_quiet(Quiet q) { _ = destruct q }
rollback_quiet(Quiet q) { id=destruct q; match print("closed",id) {err(_) => {}} }
noinline attempt(int n) {
    q=Quiet(11)
    t=Ticket(n)
    apply(sched=Scheduler(threads=3)) {
        a=spawn worker(n)
        await a
    }
    close(t)
    close_quiet(q)
}
attempt(INPUT)
"""
        for value, expected in (("-7", b"panic at line 3: cleanup\nsecondary err at line 5: Bad {code=-7}\n"),
                                ("0", b"panic at line 5: Bad {code=42}\nsecondary panic at line 3: cleanup\n")):
            self.source(source.replace("INPUT", value))
            result = self.command("run", status=1)
            self.assertEqual(result.stdout, b"closed 11\n")
            self.assertEqual(result.stderr, expected)

    def test_none(self):
        self.output("""
select(int x) { if x < 0 { none }; return x }
apply (sched = Scheduler(threads = 3)) {
    a = spawn select(-1)
    print((await a) ?? 7)
}
""", "7\n")

    def test_await_preserves_panic(self):
        self.source("""
bad(int n) { if n < 0 { panic("bad" + " argument") }; return n }
apply (sched = Scheduler(threads = 4)) {
    a = spawn bad(-1)
    print(await a)
}
""")
        result = self.command("run", status=1)
        self.assertIn(b"panic at line 2: bad argument", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_scope_finishes_after_failures(self):
        self.source("""
first() { err("first" + " failure") }
second() { panic("second" + " failure") }
last() { print("last") }
apply (sched = Scheduler(threads = 4)) {
    spawn first()
    spawn second()
    spawn last()
}
print("unreached")
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"last\n")
        self.assertIn(b"panic at line 3: second failure\nsecondary err at line 2: first failure", result.stderr)

    def test_cleanup_promotion_keeps_original_error_not_earlier_secondary(self):
        self.source("""
first(int n) { err("original "+str(n)) }
middle(int n) { err("middle "+str(n)) }
last(int n) { panic("final "+str(n)) }
apply(sched=Scheduler(threads=3)) {
    spawn first(7)
    spawn middle(8)
    spawn last(9)
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stderr, b"panic at line 4: final 9\n"
                         b"secondary err at line 2: original 7\nadditional cleanup failures\n")

    def test_parent_failure_drains_tasks(self):
        self.source("""
child() { print("finished"); panic("child") }
apply (sched = Scheduler(threads = 3)) {
    spawn child()
    panic("parent")
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"finished\n")
        self.assertIn(b"panic at line 5: parent\nsecondary panic at line 2: child", result.stderr)

    def test_owned_primary_secondary_and_later_builtin_cleanup(self):
        source = """
first(int n) { panic("child "+str(n)) }
later(int n) { print("later ran"); assert n!=0 }
void err panic main() stack(512KiB) {
    n=read_int(stdin) ?? 7
    apply (sched = Scheduler(threads=3)) {
        spawn first(n)
        spawn later(n-n)
        panic("parent "+str(n+2))
    }
}
"""
        self.source(source)
        result = self.command("run",status=1,stdin=b"7\n")
        self.assertEqual(result.stdout,b"later ran\n")
        self.assertEqual(result.stderr,b"panic at line 9: parent 9\nsecondary panic at line 2: child 7\nadditional cleanup failures\n")
        # The automatic stack ceiling must cover two nested cleanup entries
        # during a scheduler drain, not just the first task's ordinary path.
        implicit=source.replace("void err panic main() stack(512KiB) {\n", "").replace("    n=", "n=")
        implicit=implicit.rsplit("}\n",1)[0]
        self.source(implicit)
        result=self.command("run",status=1,stdin=b"7\n")
        self.assertEqual(result.stdout,b"later ran\n")
        self.assertEqual(result.stderr,b"panic at line 8: parent 9\nsecondary panic at line 2: child 7\nadditional cleanup failures\n")

    def test_scheduler_is_required(self):
        self.reject(self.square + "a = spawn square(1)", "spawn requires a scheduler")
        self.reject("print(await 4)", "await requires a scheduler")
        self.reject(self.square + "apply (sched = Scheduler()) { spawn 2 }", "named function call")
        self.reject("apply (sched = Scheduler()) { print(await 3) }", "await expects a task")

    def test_reserved_prefixes(self):
        for name in ("spawn", "await"):
            self.reject(f"let {name} = 7", "reserved")

    def test_bad_scheduler_parameters(self):
        for invalid in ("0", "-1", "8193"):
            self.reject("apply (sched = Scheduler(threads = " + invalid + ")) {}", "scheduler threads")
        for invalid in ("1", "count = 2", "threads = 2, threads = 3", "preempt = 1"):
            self.reject("apply (sched = Scheduler(" + invalid + ")) {}", "expected Scheduler")
        self.reject("apply (sched = 2) {}", "expected Scheduler")
        self.reject("#from <sched> import missing", "sched member")

    def test_runtime_worker_limits(self):
        for count in (0, -1, 8193):
            self.fails("""
run(int n) { apply (sched = Scheduler(threads = n)) { print(n) } }
""" + f"run({count})", "Denied", "err")

    def test_task_linearity(self):
        for body, message in [
            ("a = spawn square(2)", "call 'await'"),
            ("a = spawn square(2); await a; await a", "moved value"),
            ("a = spawn square(2); b = a; await b; await a", "moved value"),
            ("a = spawn square(2); a = spawn square(3); await a", "overwrite live"),
            ("a = spawn square(2); join(a)", "thread handle"),
            ("a = thread.start(square, 3); await a", "await expects a task"),
            ("a = spawn square(2); apply (sched = Scheduler()) { await a }", "own scheduler"),
            ("a = spawn square(2); arr = [a]; print(arr)", "linear"),
        ]:
            with self.subTest(body=body):
                self.reject(self.square + "apply (sched = Scheduler()) { " + body + " }", message)

    def test_task_cannot_escape(self):
        self.reject(self.square + """
start() { return spawn square(2) }
apply (sched = Scheduler()) { print(await start()) }
""", "cannot escape its scheduler")
        self.reject(self.square + """
forward(x) { return x }
apply (sched = Scheduler()) { a = spawn square(2); print(await forward(a)) }
""", "must be awaited by its owner")

    def test_capture_of_scoped_allocator(self):
        self.reject(self.square + """
apply (sched = Scheduler()) {
    apply (alloc = arena) { spawn square(2) }
}
""", "task cannot cross a scoped allocator")
        self.reject(self.square + """
work(int x) { spawn square(x) }
apply (sched = Scheduler()) {
    apply (alloc = arena) { work(3) }
}
""", "task cannot cross a scoped allocator")

    def test_external_worker_cannot_inherit_scheduler(self):
        self.reject(self.square + """
inner() { spawn square(9) }
outer() { inner() }
apply (sched = Scheduler()) {
    handle = thread.start(outer)
    join(handle)
}
""", "cannot inherit a scheduler")

    def test_thread_local_scheduler(self):
        self.output(self.square + """
work() { apply (sched = Scheduler()) { return await spawn square(9) } }
apply (sched = Scheduler()) {
    handle = thread.start(work)
    print(join(handle))
}
""", "81\n")

    def test_recursive_task_checks_stack(self):
        body = """
int err panic count(int x) {
    if x == 0 { return 1 }
    a = spawn count(x-1)
    return await a + 2
}
apply (sched = Scheduler()) { print(await spawn count(SIZE)) }
"""
        self.output(body.replace("SIZE", "17"), "35\n")
        self.fails(body.replace("SIZE", "2000"), "StackOverflow")

    def test_effect_bounds(self):
        program = self.square + """
effects(alloc, io.write, panic) main() {
    apply (sched = Scheduler(threads = COUNT)) { print(await spawn square(3)) }
}
"""
        self.output(program.replace("COUNT", "1"), "9\n")
        self.reject(program.replace("COUNT", "3"), "effect 'thread.spawn'")

    def test_no_thread_or_feature_startup_in_local_scheduler(self):
        self.source(self.square + "apply (sched = Scheduler()) { print(await spawn square(7)) }")
        for target in ("v1", "v3", "v4"):
            options = ["build", "--asm", "--target=" + target]
            asm = self.command(*options).stdout
            self.assertEqual(asm, self.command(*options).stdout)
            for op in (b"cpuid", b"xgetbv", b"rt_thread_", b"task_worker"):
                self.assertNotIn(op, asm)
            self.assertNotIn(b"rt_task_", asm)
            self.assertNotIn(b"rt_scheduler_", asm)
            if qemu := os.environ.get("QS_QEMU"):
                result = subprocess.run([qemu, "-cpu", "qemu64", "./main"], capture_output=True,
                                        cwd=self.work, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, b"49\n")

    def test_dead_worker_does_not_require_cpu_features(self):
        self.source("""
#from <math> import popcount
work(int x) { print(popcount(x)) }
apply (sched = Scheduler()) { if false { spawn work(3) } }
print(7)
""")
        asm = self.command("build", "--asm").stdout
        self.assertNotIn(b"cpuid", asm)
        self.assertNotIn(b"xgetbv", asm)
        if qemu := os.environ.get("QS_QEMU"):
            result = subprocess.run([qemu, "-cpu", "qemu64,-popcnt", "./main"], capture_output=True,
                                    cwd=self.work, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, b"7\n")

    def test_active_worker_checks_required_instructions(self):
        self.source("""
#from <math> import popcount
work(int x) { print(popcount(x)) }
apply (sched = Scheduler()) { spawn work(3) }
""")
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"popcnt", asm)
        self.assertIn(b"cpuid", asm)
        self.assertNotIn(b"xgetbv", asm)
        self.assertEqual(self.command("run").stdout, b"2\n")

    def test_immediate_task_cost_and_context(self):
        programs = (
            "print(square(7))",
            "apply (sched = Scheduler()) { print(await spawn square(7)) }",
            "apply (sched = Scheduler()) { a = spawn square(7); b = a; print(await b) }",
        )
        sizes = []
        for program in programs:
            self.source(self.square + program)
            asm = self.command("build", "--asm").stdout
            sizes.append((self.work / "main").stat().st_size)
            self.assertNotIn(b"rt_scheduler_", asm)
            self.assertNotIn(b"rt_task_", asm)
            self.assertEqual(self.command("run").stdout, b"49\n")
        for actual in sizes[1:]:
            self.assertLessEqual(actual, sizes[0] + 16)

    def test_empty_scheduler_has_no_startup_cost(self):
        self.source('print("hello")')
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.source('apply (sched = Scheduler()) { print("hello") }')
        self.command("build")
        self.assertEqual((self.work / "main").read_bytes(), image)

    def test_immediate_scoped_argument(self):
        for count in (1, 4):
            self.output("""
read(list(int) xs) { return xs[1] }
apply (sched = Scheduler(threads = COUNT)) {
    apply (alloc = arena) {
        xs = [3, 7]
        a = spawn read(xs)
        print(await a)
    }
}
""".replace("COUNT", str(count)), "7\n")

    def test_arena_result_cannot_escape(self):
        self.reject("""
make(int n) { return [n, n+1] }
apply (sched = Scheduler()) {
    xs = [3]
    apply (alloc = arena) { xs = await spawn make(1) }
    print(xs)
}
""", "scoped allocator storage may escape")

    def test_local_scheduler_does_not_delay_cleanup_past_await(self):
        self.output("""
leaf() { print("leaf") }
node() { spawn leaf(); print("node") }
apply (sched = Scheduler()) {
    await spawn node()
    print("finished")
}
""", "node\nleaf\nfinished\n")

    def test_task_survives_to_cleanup_on_intervening_failure(self):
        self.source("""
work() { print("joined"); return 1 }
check(int n) { if n == 2 { err("early") } }
apply (sched = Scheduler()) {
    a = spawn work()
    check(2)
    print(await a)
}
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"joined\n")
        self.assertIn(b"err at line 3: early", result.stderr)

    def test_task_tail_calls_share_stack_across_siblings(self):
        self.output("""
list(int) err panic down(list(int) xs, int n) {
    if n <= 0 { return xs }
    xs[0] += 1
    become up(n - 1, xs)
}
list(int) err panic up(int n, list(int) ys) {
    if n <= 0 { return ys }
    ys[0] += 2
    become down(ys, n - 1)
}
apply (sched = Scheduler(threads = 4)) {
    xs = [1]
    a = spawn down(xs, 50000)
    b = spawn up(50001, xs)
    print(await a, await b, xs)
}
""", "[75001] [75003] [1]\n")

    def test_task_cannot_tail_call_out_of_scheduler(self):
        self.reject(self.square + """
run(int n) {
    apply (sched = Scheduler()) { spawn square(2); become square(n) }
}
print(run(1))
""", "protected scope")

    def test_worker_cannot_reset_recursion_depth(self):
        self.source("""
int err panic count(int n) recursion(4) {
    if n == 0 { return 7 }
    a = spawn count(n - 1)
    total = 0
    for i in 0..40000 { total += i }
    return await a + total % 3
}
apply (sched = Scheduler(threads = 6)) {
    print(await spawn count(4))
}
""")
        self.command("build")
        for _ in range(12):
            result = subprocess.run(["./main"], cwd=self.work, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(b"RecursionLimitExceeded", result.stderr)

    def test_deferred_child_obeys_declared_depth(self):
        self.fails("""
int err(TooDeep | OutOfMemory | Denied) panic count(int n) recursion(4) {
    if n == 0 { return 7 }
    spawn count(n-1)
    return 4
}
apply (sched = Scheduler(threads = 4)) { print(await spawn count(5)) }
""", "TooDeep", "err")

    def test_stack_limit_is_inherited(self):
        program = """
consume(int n) { return n+1 }
work() stack(LIMIT) {
    a = spawn consume(812)
    return await a
}
apply (sched = Scheduler(threads = 4)) { print(work()) }
"""
        self.fails(program.replace("LIMIT", "1024"), "StackOverflow")
        self.output(program.replace("LIMIT", "8192"), "813\n")

    def test_heap_limit_is_inherited(self):
        self.fails("""
consume(int n) {
    xs = [0]
    for i in 0..n { xs.append(i) }
    return xs.len()
}
work() heap(4096) {
    a = spawn consume(8192)
    return await a
}
apply (sched = Scheduler(threads = 4)) { print(work()) }
""", "OutOfMemory", "err")

    def test_limited_tasks_run_on_other_workers(self):
        self.source("""
atomic int flag
ping() {
    flag.store(1)
    while flag.load() != 2 { }
    return 1
}
pong() {
    while flag.load() != 1 { }
    flag.store(2)
    return 2
}
work() LIMITS {
    a = spawn ping()
    b = spawn pong()
    return await a + await b
}
apply (sched = Scheduler(threads = 4)) { print(work()) }
""")
        program = self.path.read_text()
        for limits in ("stack(64KiB)", "recursion(8)", "heap(1MiB)", "stack(64KiB) recursion(8) heap(1MiB)"):
            self.source(program.replace("LIMITS", limits))
            self.command("build")
            result = subprocess.run(["./main"], cwd=self.work, capture_output=True, timeout=20)
            self.assertEqual((result.returncode, result.stdout), (0, b"3\n"), result.stderr)

    def test_limited_tasks_share_one_heap_budget(self):
        program = """
make(int n) {
    xs = [0]
    for i in 0..n { xs.append(i) }
    return xs
}
work(int n) heap(1MiB) {
    a = spawn make(n)
    b = spawn make(n)
    x = await a
    y = await b
    return x.len() + y.len()
}
apply (sched = Scheduler(threads = 4)) {
    n = read_int(stdin) ?? 1
    print(work(n))
    print(work(n))
}
"""
        self.source(program)
        self.command("build")
        for n, status, output in ((100000, 0, b"200004\n200004\n"), (200000, 1, b"")):
            result = subprocess.run(["./main"], cwd=self.work, input=f"{n}\n".encode(), capture_output=True, timeout=20)
            self.assertEqual((result.returncode, result.stdout), (status, output), result.stderr)
            if status:
                self.assertIn(b"OutOfMemory", result.stderr)

    def test_nested_heap_limits_inside_limited_tasks(self):
        self.output("""
make(int n) {
    xs = [0]
    for i in 0..n { xs.append(i) }
    return xs
}
int err(OutOfMemory) small(int n) heap(64KiB) {
    return make(n).len()
}
inner(int n) {
    match small(n) {
        ok(v) => return v
        err(_) => return -1
    }
}
work(int n) heap(1MiB) {
    a = spawn inner(n)
    b = spawn inner(n * 100)
    mine = make(n).len()
    return [await a, await b, mine, inner(n * 100)]
}
apply (sched = Scheduler(threads = 4)) {
    for i in 0..2 { print(work(1000)) }
}
""", "[1002, -1, 1002, -1]\n" * 3)

    def test_threads_inside_a_heap_limit_shared_with_tasks(self):
        self.output("""#import <thread>
make(int n) {
    xs = [0]
    for i in 0..n { xs.append(i) }
    return xs
}
size(int n) { return make(n).len() }
work(int n) heap(1MiB) {
    a = spawn make(n)
    t = thread.start(make, n)
    x = await a
    y = thread.join(t)
    return [x.len(), y.len(), size(n)]
}
apply (sched = Scheduler(threads = 4)) {
    for i in 0..2 { print(work(1000)) }
}
""", "[1002, 1002, 1002]\n" * 3)

    def test_unhandled_child_failure_after_helper_failure(self):
        self.reject("""
bad() { panic("child" + " failure") }
helper() { a = spawn bad(); err("helper") }
int err outer() {
    apply (sched = Scheduler(threads = 3)) {
        match helper() { err(e) => print(e) }
    }
    return 0
}
print(outer())
""", "add 'panic'")

    def test_failure_propagates_through_delegation(self):
        self.reject("""
bad() { panic("child") }
inner() { spawn bad() }
middle() { inner() }
int err outer() {
    apply (sched = Scheduler()) { middle() }
    return 0
}
print(outer())
""", "add 'panic'")

    def test_await_parent_catches_child_failure(self):
        for count in (1, 3):
            self.output("""
bad() { panic("child" + " failure") }
inner() { spawn bad() }
parent() { inner() }
int err outer() {
    apply (sched = Scheduler(threads = COUNT)) {
        a = spawn parent()
        match await a { panic(reason) => print("caught", reason) }
    }
    return 0
}
print(outer())
""".replace("COUNT", str(count)), "caught child failure\n0\n")

    def test_nested_task_failures_cross_scheduler_only_once(self):
        self.output("""
bad() { err("child" + " failure") }
inner() { spawn bad() }
helper() { inner() }
outer() { spawn helper() }
apply (sched = Scheduler(threads = 4)) {
    a = spawn outer()
    match await a { err(reason) => print(reason) }
    print("done")
}
print("after")
""", "child failure\ndone\nafter\n")

    def test_await_parent_reports_unhandled_child_outcome(self):
        self.reject("""
bad() { panic("child") }
inner() { spawn bad() }
int err outer() {
    apply (sched = Scheduler()) {
        a = spawn inner()
        await a
    }
    return 1
}
print(outer())
""", "add 'panic'")

    def test_scheduler_arguments_use_outer_context(self):
        program = """
count() { return 2 }
work() { print("done") }
"""
        inner = "apply (sched = Scheduler(threads = await spawn count())) { spawn work() }"
        self.reject(program + inner, "await requires a scheduler")
        self.output(program + "apply (sched = Scheduler()) { " + inner + " }", "done\n")

    def test_scheduler_in_test_settings(self):
        self.source("""
#from <sched> import Scheduler
incr(int x) { return x+1 }
test "single" (sched = Scheduler()) { v = await spawn incr(3); assert v == 4 }
test "multi" (sched = Scheduler(threads = 3)) { v = await spawn incr(10); assert v == 11 }
""")
        report = self.command("test").stdout
        self.assertIn(b"PASS single", report)
        self.assertIn(b"PASS multi", report)

    def test_stack_includes_rejected_recursion_entry(self):
        self.source("""
int err panic count(int n) recursion(1) {
    if n == 0 { return 7 }
    a = spawn count(n - 1)
    return await a
}
apply (sched = Scheduler(threads = 4)) { print(await spawn count(1)) }
""")
        report = self.command("stack").stdout.decode()
        bound = int(next(s for s in report.splitlines() if s.startswith("count:")).split("peak ")[1].split()[0])
        text = self.path.read_text()
        for source in (text, text.replace("recursion(1)", f"recursion(1) stack({bound})")):
            self.fails(source, "RecursionLimitExceeded")

    def test_runtime_assert_awaits_handle(self):
        self.source("""
twice(int x) { return x * 2 }
test "await" (sched = Scheduler(threads = 2)) {
    x = spawn twice(3)
    assert await x == 6
    assert await spawn twice(5) == 10
}
""")
        self.assertEqual(self.command("test").stdout, b"PASS await\n")

    def test_runtime_assert_keeps_child_failure(self):
        self.source("""boom(int n) { if n == 0 { panic("child failed") }; return n }
test "failure" (sched = Scheduler(threads = 2)) {
    t = spawn boom(0)
    assert await t == 1
}
""")
        result = self.command("test", status=1)
        self.assertIn(b"panic at line 1: child failed", result.stderr)
        self.assertNotIn(b"AssertionFailed", result.stderr)

    def test_proof_cannot_consume_task(self):
        self.reject(self.square + """
apply (sched = Scheduler()) {
    t = spawn square(5)
    prove assert await t == 25
}
""", "executable body")

    def test_caught_immediate_task_becomes_the_call(self):
        source = """noinline int err panic check(int n) {
    if n == 1 { err("one") }
    if n == 2 { panic("two") }
    return 10 * n
}
noinline int err panic run(int n, int threads) {
    apply (sched = Scheduler(ARGS)) {
        list(str) held = [f"held {n}"]
        a = spawn check(n)
        b = a
        first = match await b {
            ok(v) => v
            err(e) => held[0].len() + e.len()
        }
        match await spawn check(first) {
            ok(v) => return v + held.len()
            err(e) => return -1
            panic(p) => return -p.len()
        }
    }
}
show(int n) {
    match run(n, 1) {
        ok(v) => print("ok", v)
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
show(0)
show(1)
show(2)
show(3)
"""
        for arguments, direct in (("", True), ("threads = threads", False), ("threads = 2", False)):
            with self.subTest(arguments=arguments):
                self.source(source.replace("ARGS", arguments))
                listing = self.command("build", "--asm").stdout
                self.assertEqual(b"\nrt_task_" in listing or b"\nrt_scheduler_" in listing, not direct)
                self.assertEqual(self.command("run").stdout, b"ok 1\nok 91\npanic two\nok 301\n")

    def test_task_stays_queued_when_work_separates_it_from_its_await(self):
        self.source("""noinline int err work(int n) {
    print("work", n)
    if n > 1 { err("large") }
    return n
}
apply (sched = Scheduler()) {
    a = spawn work(2)
    b = spawn work(1)
    match await b {
        ok(v) => print("b", v)
        err(e) => print("b", e)
    }
    print("between")
    match await a {
        ok(v) => print("a", v)
        err(e) => print("a", e)
    }
}
""")
        self.assertIn(b"\nrt_task_", self.command("build", "--asm").stdout)
        self.assertEqual(self.command("run").stdout, self.command("run", "--no-cache").stdout)



class LambdaTasks(CompilerCase):
    def test_an_inline_function_closes_its_scheduler_when_it_fails(self):
        for inlining in ("inline", "noinline"):
            for threads in (1, 2):
                with self.subTest(inlining=inlining, threads=threads):
                    self.output("""
atomic int n = 0
worker(int d) {
    for i in 1..100000 { _ = n.add(d) }
    return d
}
INLINING int err panic step(int i) {
    apply (sched = Scheduler(threads = THREADS)) {
        let a = spawn worker(1)
        let b = spawn worker(1)
        if i == 2 { return err("two") }
        _ = await a
        _ = await b
    }
    return i
}
noinline run(int i) {
    match step(i) {
        ok(v) => print("ok", v, n.load())
        err(e) => print("err", e, n.load())
        panic(p) => print("panic", p)
    }
    n.store(0)
}
for i in [1, 2, 2, 1] { run(i) }
""".replace("INLINING", inlining).replace("THREADS", str(threads)),
                                "ok 1 200000\nerr two 200000\nerr two 200000\nok 1 200000\n")

    def test_spawn_runs_a_lambda_binding_with_its_captures(self):
        self.output("""
#from <sched> import Scheduler
let name = str(int.parse("41")) + "!"
let greet = (str to) { return name + " " + to }
let x = 3
let f = () { return x }
apply (sched = Scheduler(threads = 3)) {
    let a = spawn greet("ann")
    let b = spawn greet("bo")
    print(await a, await b, await spawn f(), await spawn f())
    mut s = 0
    for i in 0..3 {
        let k = i * 10
        let g = () { return k + 1 }
        let t = spawn g()
        s += await t
    }
    print(s)
}
""", "41! ann 41! bo 3 3\n64\n")

    def test_rejections(self):
        head = "#from <sched> import Scheduler\n"
        for source, message in [
            (head + "apply (sched = Scheduler()) {\n    mut total = 0\n    let add = (int v) { total += v }\n"
             "    let t = spawn add(5)\n    await t\n}", "a borrowed pointer cannot escape to a worker"),
            (head + "interface Speaker { str speak() }\nclass Dog { str name; speak() { return this.name } }\n"
             "dog = Dog(\"rex\")\ndyn Speaker pet = dog\nsay = () { return pet.speak() }\n"
             "apply (sched = Scheduler()) {\n    t = spawn say()\n    print(await t)\n}",
             "cannot transfer borrowed, linear or scoped type 'Speaker' to another thread"),
            (head + "let k = 2\napply (sched = Scheduler()) {\n    let t = spawn k()\n}",
             "spawn requires a named function call or a lambda binding"),
            ("let f = () { return 1 }\nlet t = spawn f()", "spawn requires a scheduler"),
            (head + "identity(x) { return x }\npair(int n) {\n    apply (sched = Scheduler()) {\n"
             "        first = spawn identity\n        return await first\n    }\n}\nprint(pair(1))",
             "spawn requires a named function call"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
