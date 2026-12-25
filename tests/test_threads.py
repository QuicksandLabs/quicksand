import os
import subprocess

from support import CompilerCase


class Threads(CompilerCase):
    worker = "square(int x) { return x * x }\n"

    def test_typed_entry_and_reverse_join(self):
        self.output("""
#import <thread>
worker(int a, int b = 5) { return a * 100 + b }
a = thread.start(worker, 20, name = "first", stack = 256KiB)
b = thread.start(worker, 10, b = 7, name = "second")
print(thread.join(b), join(a))
""", "1007 2005\n")

    def test_mutating_worker_requires_copy_of_live_dynamic_owner(self):
        source="""noinline int err(OutOfMemory) change(list(int) values) {
    values.append(9)
    return values.len()
}
"""
        self.reject(source+"""
values=[1,2]
task=thread.start(change,values)
print(join(task),values)
""","requires copy(argument)")
        self.reject(source+"""
values=[1,2]
alias=values
task=thread.start(change,values)
print(join(task),alias)
""","requires copy(argument)")
        self.output(source+"""
values=[1,2]
task=thread.start(change,copy(values))
print(join(task),values)
""","3 [1, 2]\n")
        self.output(source+"""
values=[1,2]
task=thread.start(change,values)
print(join(task))
""","3\n")
        self.output(source+"""
values=[1,2]
match thread.start(change,values,name="this name is too long") {
    err(e)=>print(e,values)
    ok(t)=>print(join(t))
}
""","TooLong [1, 2]\n")
        self.reject(source+"""
values=[1,2]
match thread.start(change,values) {
    err(e)=>print(e)
    ok(t)=>match join(t) {
        err(e)=>print(e,values)
        ok(n)=>print(n)
    }
}
""","requires copy(argument)")
        self.output("""
noinline int read(list(int) values) { return values.len() }
values=[1,2]
task=thread.start(read,values)
print(join(task),values)
""","2 [1, 2]\n")

    def test_imports_and_generic_worker(self):
        self.output("""
#from <thread> import start, join
identity(x) { return x }
a = start(identity, "quicksand")
b = start(identity, 810)
print(join(a), join(b))
""", "quicksand 810\n")

    def test_joins_zero_argument_worker(self):
        self.output("""
worker() { print("done") }
t = thread.start(worker)
join(t)
print("after")
""", "done\nafter\n")

    def test_move_thread_and_pass_result(self):
        self.output(self.worker + """
fork(int x) { return thread.start(square, x) }
handle = fork(22)
moved = handle
print(join(moved), join(fork(-5)))
""", "484 25\n")

    def test_closed_thread_handles_use_native_words(self):
        self.source("""
noinline square(int x) {return x*x}
a=thread.start(square,7)
b=a
print(join(b))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"49\n")
        report=self.command("lower").stdout
        self.assertIn(b"start OS thread, native handle",report)
        self.assertIn(b"join OS thread, native handle",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_track>",listing)
        self.assertNotIn(b"<rt_consume>",listing)
        self.source("""
noinline square(int x) {return x*x}
noinline fork(int x) {return thread.start(square,x)}
h=fork(8)
print(join(h))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"64\n")

    def test_native_thread_worker_packets(self):
        source = """
struct Pair { int a; float b }
noinline work(Pair p,int d) { return p.a+d,p.b*2.0,true }
noinline scalar(int n) { return n*n }
noinline empty(int n) { assert n==7 }
a=thread.start(work,Pair(3,1.25),4,name="native",stack=256KiB)
b=thread.start(scalar,9)
c=thread.start(empty,7)
print(join(a),join(b))
join(c)
thread.scope { thread.start(empty,7) }
"""
        self.source(source)
        expected=b"(7, 2.5, true) 81\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"start OS thread, native handle, native word packet",report)
        self.assertIn(b"join OS thread, native handle, native word packet",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"rt_thread_start_words:",listing)
        self.assertIn(b"rt_thread_join_words:",listing)
        self.assertNotIn(b"rt_thread_start:",listing)
        self.assertNotIn(b"rt_thread_join:",listing)
        mixed=source+'\nnoinline managed(str s) {return s+"!"}\nt=thread.start(managed,"x")\nprint(join(t))'
        self.source(mixed)
        self.assertEqual(self.command("run","--no-cache").stdout,expected+b"x!\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"rt_thread_start:",listing)
        self.assertIn(b"rt_thread_join:",listing)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"native word packet",report)

    def test_native_scalar_thread_rest_span_packets(self):
        source="""
noinline worker(int prefix,int ...xs) { return prefix+xs.sum() }
a=thread.start(worker,7,1,2,3,name="span",stack=256KiB)
b=thread.start(worker,10,4,5)
c=thread.start(worker,20)
print(join(b),join(a),join(c))
bad=thread.start(worker,0,2147483647,1)
match join(bad) { err(e)=>print(e) ok(v)=>print(v) }
for i in 1..20 {
    t=thread.start(worker,i,i+1,i+2)
    assert join(t)==3*i+3
}
"""
        expected=b"19 13 20\nPanicked\n"
        for text,suffix,helper,count in (
            (source,b"",b"<rt_thread_start_span_words>",5),
            (source+'\nnoinline managed(str s) {return s+"!"}\nm=thread.start(managed,"x")\nprint(join(m))',b"x!\n",b"<rt_thread_start_span_words>",5),
            (source+'\nnoinline owned(int n) {return "value"+str(n)}\nt=thread.start(owned,7)\nprint(join(t))',b"value7\n",b"<rt_thread_start_typed_span_words>",5),
            (source+'\nprint(worker(2,3))',b"5\n",None,0),
            (source,b"",b"<rt_thread_start_span_words>",5)):
            self.source(text)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"scalar rest span copied into worker workspace"),count)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            listing=self.command("build","--asm","--no-cache").stdout
            if helper: self.assertIn(helper,listing)
            if text==source:
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
                for generic in (b"<rt_stack_args>",b"<rt_clone>"):
                    self.assertNotIn(generic,listing)
        self.source("""
noinline worker(int ...xs) { return xs.sum() }
a=thread.start(worker,1,2,3)
b=thread.start(worker,4,5)
c=thread.start(worker)
print(join(a),join(b),join(c))
""")
        self.assertEqual(self.command("run").stdout,b"6 9 0\n")
        listing=self.command("build","--asm","--no-cache").stdout
        for generic in (b"<rt_stack_args>",b"<rt_clone>",b"<rt_drop>"):
            self.assertNotIn(generic,listing)
        self.output("""
noinline worker(int ...xs) { return xs.sum() }
match thread.start(worker,1,2,3,name="this name is too long") {
    err(e)=>print(e)
    ok(t)=>print(join(t))
}
t=thread.start(worker,4,5)
print(join(t))
""","TooLong\n9\n")
        self.assertEqual(self.command("lower").stdout.count(b"scalar rest span copied into worker workspace"),2)

    def test_native_mixed_thread_rest_spans_preserve_source_and_evaluation_order(self):
        source="""
noinline worker(int ...xs) { return xs.sum() }
int a[3]=[1,2,3]
t=thread.start(worker,10,...a,20)
a[0]=99
print(join(t),a)
b=[1,2,3,4]
u=thread.start(worker,0,...b[1:3],10)
b[1]=99
print(join(u),b)
c=[1,2,3,4]
v=thread.start(worker,0,...c[:],c.pop())
print(join(v),c)
"""
        expected=b"36 [99, 2, 3]\n15 [1, 99, 3, 4]\n14 [1, 2, 3]\n"
        for text in (source,source+"\nprint(worker(7,8))",source):
            self.source(text)
            rejected=text!=source
            self.assertEqual(self.command("run").stdout,expected+(b"15\n" if rejected else b""))
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"scalar rest span copied into worker workspace"),0 if rejected else 3)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if not rejected:
                self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
                self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
                self.assertIn(b"direct fixed-array store, no copy on write",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_stack_args>",b"<rt_clone>",b"<rt_drop>"):
                    self.assertNotIn(generic,listing)

    def test_native_thread_rest_borrows_caller_list_through_worker_handle_frame(self):
        source="""
noinline worker(int ...xs) { return xs.sum() }
noinline run_one(list(int) ys,int prefix) {
    int total=0
    for i in 0..7 {
        t=thread.start(worker,i,...ys[:2],prefix+i)
        moved=t
        total+=join(moved)
    }
    return total
}
a=[3,4,5]
print(run_one(a,1),run_one([7,8,9],2))
a[0]=99
print(a)
"""
        fallback=source+"""
noinline relay(list(int) a) { return run_one(a,3) }
print(relay([1,2,3]))
"""
        expected=b"120 192\n[99, 4, 5]\n"
        for text in (source,fallback,source):
            self.source(text)
            rejected=text==fallback
            self.assertEqual(self.command("run").stdout,expected+(b"104\n" if rejected else b""))
            self.assertEqual(self.command("run","--no-cache").stdout,expected+(b"104\n" if rejected else b""))
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"scalar rest span copied into worker workspace"),0 if rejected else 1)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if not rejected:
                self.assertEqual(report.count(b"typed argument frame ABI, packed list arguments"),2)
                self.assertIn(b"16-byte borrowed subview",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_stack_args>",b"<rt_clone>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)

    def test_native_thread_slice_arguments_snapshot_at_launch(self):
        source="""
noinline worker(list(int) xs,int i) { return 10*xs[i]+xs.len() }
a=[1,2,3,4]
t=thread.start(worker,a[:],2,stack=64KiB)
a[2]=99
u=thread.start(worker,a[1:3],1)
a[2]=17
print(join(u),join(t),a)
"""
        fallback=source+"\nprint(worker([3,4],0))"
        expected=b"992 34 [1, 2, 17, 4]\n"
        for text in (source,fallback,source):
            self.source(text)
            rejected=text==fallback
            self.assertEqual(self.command("run").stdout,expected+(b"32\n" if rejected else b""))
            self.assertEqual(self.command("run","--no-cache").stdout,expected+(b"32\n" if rejected else b""))
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"scalar slice span copied into worker workspace"),0 if rejected else 2)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if not rejected:
                self.assertIn(b"native indexed store, statically unique owner",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_clone>",b"<rt_set_bits>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.source("""
noinline length(list(int) xs) {return xs.len()}
a=[1,2,3]
t=thread.start(length,a[1:1])
a[0]=9
print(join(t))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"0\n")
        self.assertEqual(self.command("lower").stdout.count(b"scalar slice span copied into worker workspace"),1)
        # An unproved consumer must not let any caller enter the
        # worker's private span ABI.
        self.source("""
noinline length(list(int) xs) {return xs.len()}
a=[1,2,3]
bad=thread.start(length,a[1:1])
print(join(bad))
match thread.start(length,a[:],name="this name is too long") {
    err(e)=>print(e)
    ok(t)=>print(join(t))
}
t=thread.start(length,a[1:])
print(join(t))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"0\nTooLong\n2\n")
        self.assertNotIn(b"scalar slice span copied into worker workspace",self.command("lower").stdout)

    def test_native_fixed_array_sources_for_thread_slice_packets(self):
        source="""
noinline worker(list(int) xs,int i) {return xs[i]}
int a[3]=[1,2,3]
t=thread.start(worker,a[:],1)
a[1]=9
u=thread.start(worker,a[1:],0)
a[1]=3
print(join(u),join(t),a)
int zeroes[8]
v=thread.start(worker,zeroes[2:5],2)
zeroes[4]=11
print(join(v),zeroes[4])
"""
        fallback=source+"\nprint(worker([5],0))"
        expected=b"9 2 [1, 3, 3]\n0 11\n"
        for text in (source,fallback,source):
            self.source(text)
            rejected=text==fallback
            self.assertEqual(self.command("run","--no-cache").stdout,expected+(b"5\n" if rejected else b""))
            self.assertEqual(self.command("run").stdout,expected+(b"5\n" if rejected else b""))
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"scalar slice span copied into worker workspace"),0 if rejected else 3)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if not rejected:
                self.assertEqual(report.count(b"inline stack storage"),2)
                self.assertNotIn(b"escaping heap storage",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_clone>",b"<rt_set_bits>"):
                    self.assertNotIn(generic,listing)

    def test_native_fixed_thread_slice_after_last_source_use(self):
        source="""
noinline worker(list(int) xs){return xs.sum()}
noinline fork(int n) {
    int a[5]=[n,n+1,n+2,n+3,n+4]
    t=thread.start(worker,a[1:4])
    return t
}
t=fork(7)
u=fork(10)
print(join(t),join(u))
"""
        expected=b"27 36\n"
        for text,suffix,native in (
            (source,b"",True),
            (source+"\nprint(worker([1,2,3]))",b"6\n",False),
            (source,b"",True)):
            self.source(text)
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertEqual(b"scalar slice span copied into worker workspace" in report,native)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if native:
                self.assertIn(b"inline stack storage",report)
                self.assertNotIn(b"escaping heap storage",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_array_unique_packed>",b"<rt_clone>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        # A small nonzero-origin slice is copied from its actual fixed
        # source; the surrounding payload does not become a heap owner.
        for n in (8,8192):
            self.source(f"""
noinline worker(list(int) xs) {{ return xs.sum() }}
noinline fork(int seed) {{
    int a[{n}]
    a[2]=seed
    a[3]=seed+1
    return thread.start(worker,a[2:4])
}}
print(join(fork(17)))
""")
            self.assertEqual(self.command("run","--no-cache").stdout,b"35\n")
            report=self.command("lower").stdout
            self.assertIn(b"inline stack storage",report)
            self.assertIn(b"scalar slice span copied into worker workspace",report)
            self.assertNotIn(b"escaping heap storage",report)
            listing=self.command("build","--asm","--no-cache").stdout
            self.assertNotIn(b"<rt_array_unique_packed>",listing)

    def test_native_thread_scope_rest_packets_survive_reuse_of_same_launch_site(self):
        self.source("""
noinline worker(int ...xs) { print(xs.sum()) }
thread.scope {
    for i in 1..32 { thread.start(worker,i,i+1,i+2) }
}
""")
        expected=[3*i+3 for i in range(1,33)]
        for flags in (("--no-cache",),("--numa","--no-cache"),()):
            lines=self.command("run",*flags).stdout.splitlines()
            self.assertEqual(sorted(map(int,lines)),expected)
        report=self.command("lower").stdout
        self.assertIn(b"scalar rest span copied into worker workspace",report)
        listing=self.command("build","--asm","--no-cache").stdout
        for generic in (b"<rt_stack_args>",b"<rt_clone>",b"<rt_drop>"):
            self.assertNotIn(generic,listing)

    def test_native_unique_thread_owned_results(self):
        source = """
noinline worker(int n) {if n<0 {panic("bad")}; return "value"+str(n)}
noinline scalar(int n) {return n*n}
a=thread.start(worker,7,name="unique",stack=256KiB)
b=thread.start(worker,9)
c=thread.start(scalar,4)
x=join(a)
y=join(b)
print(x,y,join(c))
bad=thread.start(worker,-1)
match join(bad) {err(e)=>print(e)}
thread.scope { thread.start(worker,13) }
"""
        expected=b"value7 value9 16\nPanicked\n"
        self.source(source)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"join OS thread, native handle, native word packet, native unique text result",report)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"rt_thread_start_typed_words:",asm)
        self.assertIn(b"rt_thread_join_typed_words:",asm)
        self.assertNotIn(b"rt_thread_start_typed:",asm)
        mixed=source+'\nnoinline managed(str s) {return s+"!"}\nt=thread.start(managed,"x")\nprint(join(t))'
        self.source(mixed)
        self.assertEqual(self.command("run","--no-cache").stdout,expected+b"x!\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"rt_thread_start_typed:",asm)
        self.assertIn(b"rt_thread_join_typed:",asm)

    def test_native_unique_thread_large_result_handoffs(self):
        self.source("""
noinline worker(int n) {return "x"*n}
int64 total=0
for i in 0..63 {
    t=thread.start(worker,40000+i)
    text=join(t)
    total+=text.len()
}
print(total)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,f"{64*40000+sum(range(64))}\n".encode())
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"native unique text result",report)

    def test_native_unique_thread_scalar_list_results(self):
        source="""
noinline worker(int n) {return [i*2 for i in 0..n]}
noinline fork(int n) {return thread.start(worker,n)}
a=fork(7)
b=fork(9)
empty=fork(-1)
x=join(a)
y=join(b)
x[0]=11
print(join(empty).len(),x.sum(),y.sum(),x,y)
"""
        expected=b"0 67 90 [11, 2, 4, 6, 8, 10, 12, 14] [0, 2, 4, 6, 8, 10, 12, 14, 16, 18]\n"
        for text,suffix,native in (
            (source,b"",True),
            (source+'\nnoinline legacy(str x) {return x+"!"}\nm=thread.start(legacy,"x")\nprint(join(m))',b"x!\n",True),
            (source+'\nprint(worker(2))',b"[0, 2, 4]\n",False),
            (source,b"",True)):
            self.source(text)
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertEqual(b"native unique scalar list result" in report,native)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if native:
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"rt_thread_transfer_unique_list:",listing)
                if text==source:
                    self.assertIn(b"rt_thread_start_typed_words:",listing)
                    self.assertIn(b"rt_thread_join_typed_words:",listing)
                    self.assertNotIn(b"<rt_move_packed>",listing)
                    self.assertNotIn(b"<rt_drop_packed>",listing)
                    self.assertNotIn(b"<rt_drop>",listing)
                    self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.source("""
noinline worker(int n) {return [i%17 for i in 0..n-1]}
int64 total=0
for i in 1..64 {
    t=thread.start(worker,40000+i)
    xs=join(t)
    total+=xs.len()
}
print(total)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"2562080\n")
        self.assertIn(b"native unique scalar list result",self.command("lower").stdout)

    def test_native_taken_thread_rest_and_slice_results(self):
        source="""
noinline worker(int prefix,int ...xs) {
    if xs.len()>0 {xs[0]+=prefix}
    return xs
}
a=thread.start(worker,10,1,2,3)
b=thread.start(worker,20,7,8)
c=thread.start(worker,30)
print(join(a),join(b),join(c))
"""
        expected=b"[11, 2, 3] [27, 8] []\n"
        for text,suffix,native in (
            (source,b"",True),
            (source+"\nprint(worker(2,3))",b"[5]\n",False),
            (source,b"",True)):
            self.source(text)
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"scalar rest span copied into worker-owned list"),3 if native else 0)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if native:
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"rt_thread_start_taken_span_words:",listing)
                for generic in (b"<rt_stack_args>",b"<rt_clone>",b"<rt_drop>",b"<rt_move_packed>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.source("""
noinline worker(int prefix,list(int) xs,int suffix) {
    xs[0]+=prefix
    xs[-1]+=suffix
    return xs
}
a=[1,2,3,4,5]
t=thread.start(worker,10,a[1:4],20)
a[2]=90
print(join(t),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[12, 3, 24] [1, 2, 90, 4, 5]\n")
        self.assertIn(b"scalar slice span copied into worker-owned list",self.command("lower").stdout)
        listing=self.command("build","--asm","--no-cache").stdout
        for generic in (b"<rt_view_words>",b"<rt_drop>",b"<rt_clone>"):
            self.assertNotIn(generic,listing)
        self.source("""
noinline worker(int ...xs){return xs}
noinline run_one(list(int) ys,int n) {
    t=thread.start(worker,3,...ys[:3],7)
    moved=t
    return join(moved)[n]
}
print(run_one([5,6,7,8],3))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"7\n")
        report=self.command("lower").stdout
        self.assertIn(b"scalar rest span copied into worker-owned list",report)
        self.assertIn(b"typed argument frame ABI, packed list arguments",report)
        listing=self.command("build","--asm","--no-cache").stdout
        for generic in (b"<rt_view_words>",b"<rt_stack_args>",b"<rt_clone>"):
            self.assertNotIn(generic,listing)

    def test_native_thread_borrow_relays_close_rest_and_handle_edges(self):
        source="""
noinline worker(list(int) items) {return items}
noinline start(list(int) rows) {return thread.start(worker, rows[:])}
noinline helper(list(int) rows) {return start(rows[1:])}
noinline fork_worker(int ...inputs) {return helper(inputs)}
noinline run_one(int i) {return fork_worker(i,i+1,i+2,i+3,i+4)}
for i in 1..25 {
    a=run_one(i)
    b=run_one(i+10)
    y=join(b)
    x=join(a)
    assert y==[i+11,i+12,i+13,i+14]
    assert x==[i+1,i+2,i+3,i+4]
}
print("ok")
"""
        for text,expected,native in (
            (source,b"ok\n",True),
            (source+"\nprint(worker([7,8]))",b"ok\n[7, 8]\n",False),
            (source,b"ok\n",True)):
            self.source(text)
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
            self.assertEqual(self.command("run").stdout,expected)
            report=self.command("lower").stdout
            self.assertEqual(b"scalar slice span copied into worker-owned list" in report,native)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if native:
                self.assertEqual(report.count(b"typed argument frame ABI, packed list arguments, register scalar result"),3)
                self.assertEqual(report.count(b"16-byte borrowed subview"),2)
                self.assertIn(b"native pointer/count pack int arguments on stack",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_stack_args>",b"<rt_clone>",b"<rt_drop>",b"<rt_result>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.source("""
noinline worker(list(int) items) {return items}
noinline start(list(int) rows){return thread.start(worker,rows[:])}
noinline helper(list(int) rows){return start(rows[1:])}
a=[1,2,3,4,5]
t=helper(a)
a[1]=99
print(join(t),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[2, 3, 4, 5] [1, 99, 3, 4, 5]\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"16-byte borrowed subview"),2)
        self.assertIn(b"native unique scalar list result",report)
        self.source("""
noinline worker(list(int) items) {return items}
noinline relay(bool first,list(int) rows) {
    if first {return thread.start(worker,rows[:2])}
    return thread.start(worker,rows[1:])
}
a=[1,2,3,4]
x=relay(true,a)
y=relay(false,a)
a[0]=99
print(join(x),join(y),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[1, 2] [2, 3, 4] [99, 2, 3, 4]\n")
        self.assertIn(b"scalar slice span copied into worker-owned list",self.command("lower").stdout)
        # A relay also called from an unproved mutating frame cannot
        # silently select a different argument ABI at just one entry.
        self.source("""
noinline worker(list(int) items){return items}
noinline start(list(int) rows){return thread.start(worker,rows[:])}
noinline helper(list(int) rows){return start(rows[1:])}
noinline opaque(list(int) xs) {xs[1]=77; return helper(xs)}
a=[1,2,3,4,5]
t=helper(a)
u=opaque(copy(a))
print(join(t),join(u),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[2, 3, 4, 5] [77, 3, 4, 5] [1, 2, 3, 4, 5]\n")
        self.assertNotIn(b"native unique scalar list result",self.command("lower").stdout)

    def test_native_thread_whole_list_inputs_and_fixed_stack_origin(self):
        self.source("""
noinline worker(list(int) xs){xs[0]+=10; return xs}
a=[1,2,3,4,5]
t=thread.start(worker,a)
a[0]=99
print(join(t),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[11, 2, 3, 4, 5] [99, 2, 3, 4, 5]\n")
        report=self.command("lower").stdout
        self.assertIn(b"scalar whole list span copied into worker-owned list",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_clone>",listing)
        self.assertNotIn(b"<rt_drop>",listing)
        source="""
noinline worker(list(int) xs){return xs[1:]}
noinline fork(int n) {
    int a[4]=[n,n+1,n+2,n+3]
    return thread.start(worker,a)
}
t=fork(7)
u=fork(10)
print(join(t),join(u))
"""
        expected=b"[8, 9, 10] [11, 12, 13]\n"
        for text,suffix,native in (
            (source,b"",True),
            (source+"\nprint(worker([1,2,3]))",b"[2, 3]\n",False),
            (source,b"",True)):
            self.source(text)
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertEqual(b"scalar whole list span copied into worker-owned list" in report,native)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if native:
                self.assertIn(b"inline stack storage, packed stores, descriptor-free frame",report)
                self.assertIn(b"move dead scalar owner into independent range, no allocation",report)
                self.assertNotIn(b"escaping heap storage",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_view_words>",b"<rt_array_unique_packed>",b"<rt_array>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.source("""
noinline worker(list(int) xs) {return xs.sum()}
int a[4]=[1,2,3,4]
x=thread.start(worker,a)
a[0]=99
y=thread.start(worker,a)
a[0]=3
print(join(x),join(y),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"10 108 [3, 2, 3, 4]\n")
        report=self.command("lower").stdout
        self.assertIn(b"scalar whole list span copied into worker workspace",report)
        self.assertIn(b"inline stack storage",report)
        self.assertNotIn(b"escaping heap storage",report)
        # Evaluation of a later argument may change the original list
        # before launch. Keep its already-formed earlier argument value.
        self.source("""
noinline worker(list(int) xs,int x) {return xs.len()*100+x}
a=[1,2,3]
t=thread.start(worker,a,a.pop())
print(join(t),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"303 [1, 2]\n")

    def test_native_thread_returned_subrange_moves_dead_owner(self):
        source="""
noinline worker(list(int) xs,int lo,int hi) {return xs[lo:hi]}
a=[1,2,3,4,5]
x=thread.start(worker,a[:],1,4)
y=thread.start(worker,a[:],0,0)
a[2]=99
xs=join(x)
xs.append(99)
print(join(y),xs,a)
"""
        expected=b"[] [2, 3, 4, 99] [1, 2, 99, 4, 5]\n"
        for text,suffix,native in (
            (source,b"",True),
            (source+"\nprint(worker([6,7,8],1,3))",b"[7, 8]\n",False),
            (source,b"",True)):
            self.source(text)
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertEqual(b"move dead scalar owner into independent range, no allocation" in report,native)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if native:
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"<rt_take_unique_range>",listing)
                for generic in (b"<rt_snapshot_unique_span>",b"<rt_view_words>",b"<rt_clone>"):
                    self.assertNotIn(generic,listing)
                self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        self.source("""
noinline worker(list(int) xs) {
    y=xs[1:]
    print(xs[0])
    return y
}
a=[1,2,3,4,5]
t=thread.start(worker,a[:])
print(join(t),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"1\n[2, 3, 4, 5] [1, 2, 3, 4, 5]\n")
        report=self.command("lower").stdout
        self.assertIn(b"worker workspace, native unique scalar list result",report)
        self.assertNotIn(b"move dead scalar owner",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_take_unique_range>",listing)
        source="""
noinline worker(list(int) xs,int lo) {return xs[lo:]}
a=[1,2,3]
t=thread.start(worker,a[:],-1)
print(a[0])
join(t)
"""
        self.fails(source,"Panicked","err")
        self.assertIn(b"move dead scalar owner into independent range, no allocation",self.command("lower").stdout)

    def test_native_readonly_thread_span_with_fresh_list_result(self):
        self.source("""
noinline worker(int prefix,list(int) xs,int suffix) {
    return [x+prefix+suffix for x in xs]
}
a=[1,2,3,4,5]
t=thread.start(worker,10,a[1:4],20)
a[2]=90
print(join(t),a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[32, 33, 34] [1, 2, 90, 4, 5]\n")
        report=self.command("lower").stdout
        self.assertIn(b"scalar slice span copied into worker workspace, native unique scalar list result",report)
        self.assertNotIn(b"worker-owned list",report)

    def test_native_unique_thread_scalar_list_discard_and_panic(self):
        self.source("""
noinline worker(int n) {return [i*2 for i in 0..n]}
for i in 1..8 {thread.scope {thread.start(worker,5000+i)}}
noinline discard(int n) {
    t=thread.start(worker,n)
    join(t)
}
for i in 1..8 {discard(5000+i)}
print("ok")
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"ok\n")
        report=self.command("lower").stdout
        self.assertIn(b"native unique scalar list result",report)
        source="""
noinline worker(int n) {
    xs=[i*2 for i in 0..5000]
    assert n>0
    return xs
}
a=thread.start(worker,0)
join(a)
"""
        self.fails(source,"Panicked","err")
        self.assertIn(b"native unique scalar list result",self.command("lower","--no-cache").stdout)

    def test_native_linear_thread_call_packets(self):
        self.source("""
noinline square(int x) {return x*x}
noinline fork(int x) {return thread.start(square,x)}
noinline relay(h) {return h}
noinline choose(bool b,a,c) {
    if b { join(a); return c }
    join(c)
    return a
}
noinline combine(a,b) {return join(a)+join(b)}
print(join(relay(fork(9))),join(choose(true,fork(2),fork(3))),join(choose(false,fork(4),fork(5))),combine(fork(6),fork(7)))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"81 9 16 85\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline fork, typed argument frame ABI, register scalar result",report)
        self.assertIn(b"noinline relay, typed argument frame ABI, register scalar result",report)
        self.assertIn(b"noinline choose, typed argument frame ABI, register scalar result",report)
        self.assertIn(b"noinline combine, typed argument frame ABI, register scalar result",report)
        self.assertIn(b"start OS thread, native handle",report)
        self.assertIn(b"join OS thread, native handle",report)
        self.assertEqual(self.command("run").stdout,b"81 9 16 85\n")
        self.source("""
noinline worker(int x) { if x<0 {panic("bad worker")}; print(x); return x }
noinline fork(int x) {return thread.start(worker,x)}
noinline combine(a,b) {return join(a)+join(b)}
a=fork(-1)
b=fork(42)
match combine(a,b) { err(reason)=>print(reason) }
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"42\nPanicked\n")

    def test_native_thread_calls_with_task_scheduler(self):
        self.source("""noinline square(int x) {return x*x}
noinline fork(int x) {return thread.start(square,x)}
noinline relay(h) {return h}
noinline finish(h) {return join(h)}
noinline task(int x) {return x+3}
apply (sched=Scheduler(threads=3)) {
    t=spawn task(12)
    print(finish(relay(fork(7))),await t)
}
""")
        self.assertEqual(self.command("run","--no-cache","--require-algebraic-result").stdout,b"49 15\n")
        report=self.command("lower","--require-algebraic-result").stdout
        self.assertIn(b"spawn task, scalar word packet",report)
        self.assertIn(b"noinline fork, typed argument frame ABI, register scalar result",report)
        self.assertIn(b"noinline relay, typed argument frame ABI, register scalar result",report)
        self.assertIn(b"noinline finish, typed argument frame ABI, register scalar result",report)

    def test_principal_thread_result_keeps_actual_worker_identity(self):
        self.source("""
square(int x) {return x*x}
fork(int x) {return thread.start(square,x)}
relay(int x) {return fork(x)}
finish(h) {return join(h)}
print(finish(relay(4)),join(fork(5)))
""")
        self.assertEqual(self.command("run").stdout,b"16 25\n")
        report=self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"fork: algebraic result Thread(int)",report)
        self.assertIn(b"relay: algebraic result Thread(int)",report)
        self.assertIn(b"finish: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report)
        self.source("""
square(int x){return x*x}
other(int x){return x+1}
fork(bool b,int x){if b {return thread.start(square,x)}; return thread.start(other,x)}
print(join(fork(true,3)))
""")
        self.assertIn(b"different worker specializations",self.command("check","--require-algebraic-result",status=1).stderr)

        self.source("""
generic T
worker(T value){return 1}
fork(bool b){if b {return thread.start(worker,1)}; return thread.start(worker,"x")}
print(join(fork(true)))
""")
        self.assertIn(b"different worker specializations",self.command("check","--require-algebraic-result",status=1).stderr)

    def test_owned_result_spans_slots(self):
        self.output("""
worker() { return 1, "hi" + "there", [2,3] }
t = thread.start(worker)
x, y, z = join(t)
print(x, y, z)
""", "1 hithere [2, 3]\n")

    def test_arguments_are_independent(self):
        self.output("""
struct Box { str label; list(int) values }
worker(Box x) {
    x.values[0] = 11
    x.label = x.label + "cd"
    return x
}
x = Box("ab", [3,4])
t = thread.start(worker, x)
x.values.append(12)
y = join(t)
print(x.label, x.values, y.label, y.values)
""", "ab [3, 4, 12] abcd [11, 4]\n")

    def test_nested_ownership_and_reversed_views(self):
        self.output("""
worker(list(list(int)) rows) { rows[1].append(5); return rows }
d = [[1,2], [7,8]]
t = thread.start(worker, d[:])
d[1][1] = -20
print(join(t), d)
""", '[[1, 2], [7, 8, 5]] [[1, 2], [7, -20]]\n')

    def test_shared_swiss_table(self):
        self.output("""
worker(dict(int, str) data) { data[10] = "new"; return data }
d = {10: "o" + "ld", 11: "abc"}
t = thread.start(worker, d)
d[9] = "other"
print(join(t), d)
""", "{10: new, 11: abc} {10: old, 11: abc, 9: other}\n")

    def test_nested_workers(self):
        self.output("""
worker(str x) { return x + "!" }
parent(str msg) {
    a = thread.start(worker, msg)
    b = thread.start(worker, msg)
    return join(a) + join(b)
}
t = thread.start(parent, "abc" + "d")
print(join(t))
""", "abcd!abcd!\n")

    def test_direct_result_survives_child_exit(self):
        self.output("""
worker(int n) { return [i for i in 0..n] }
t = thread.start(worker, 234567)
numbers = join(t)
numbers.append(44)
print(numbers.len(), numbers[129111], numbers[-1])
""", "234569 129111 44\n")

    def test_repeated_handoffs(self):
        self.output("""
worker(int i) { return i, "x" * 40000 }
total = 0
for i in 0..127 {
    t = thread.start(worker, i)
    n, text = join(t)
    total += text.len() + n
}
print(total)
""", f"{128 * 40000 + sum(range(128))}\n")

    def test_many_workers_one_owner(self):
        workers = 24
        self.output("""
worker(list(int) xs, int k) {
    xs[k] = -k
    for i in 0..2000 { xs.append(i) }
    return xs
}
source = [i for i in 0..40000]
""" + "".join(f"w{j} = thread.start(worker, source, {j})\n" for j in range(workers)) +
                    "source[3] = 11\ntotal = 0\n" +
                    "".join(f"a{j} = join(w{j})\ntotal += a{j}[{j}] + a{j}[-1]\n"
                            for j in reversed(range(workers))) +
                    "print(total, source[3], source.len())\n",
                    f"{workers * 2000 - sum(range(workers))} 11 40001\n")

    def test_panic_is_a_join_error(self):
        self.output("""
worker(int x) { if x < 0 { panic("bad" + " argument") }; return x }
t = thread.start(worker, -1)
match join(t) { err(reason) => { print("caught", reason) } }
""", "caught Panicked\n")

    def test_worker_error_retains_reason(self):
        self.output("""
worker(str msg) { if msg.len() > 2 { err(msg + " failed") }; return 12 }
t = thread.start(worker, "load")
match join(t) { err(reason) => { print(reason) } }
""", "load failed\n")

    def test_parent_failure_waits_for_worker(self):
        self.source("""
worker() { print("worker") }
t = thread.start(worker)
panic("parent")
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"worker\n")
        self.assertIn(b"panic at line 4: parent", result.stderr)

    def test_worker_failure_during_parent_cleanup(self):
        self.source("""
worker() { panic("inside") }
t = thread.start(worker)
panic("parent")
""")
        result = self.command("run", status=1)
        self.assertIn(b"panic at line 4: parent\nsecondary err at line 4: Panicked", result.stderr)

    def test_explicit_stack_limit(self):
        self.fails(self.worker + "t = thread.start(square, 8, stack = 1)\nprint(join(t))", "Panicked", "err")

    def test_invalid_worker_and_handle_use(self):
        for body, message in [
            ("t = thread.start(square, 3)", "call 'join'"),
            ("thread.start(square, 3)", "discard a linear value"),
            ("t = thread.start(square, 1)\njoin(t)\njoin(t)", "moved value"),
            ("t = thread.start(square, 3)\nt = thread.start(square, 2)\njoin(t)", "overwrite live"),
            ("t = thread.start(square, 4)\nu = t\njoin(u)\njoin(t)", "moved value"),
            ("t = thread.start(square, 2)\nprint(t)\njoin(t)", "linear value"),
            ("join(1)", "thread handle"),
            ("thread.start(5)", "named worker"),
            ("thread.start(absent, 4)", "worker function"),
            ("thread.start(square)", "missing argument"),
            ("thread.start(square, 4, stack = 0)", "thread stack"),
            ("thread.start(square, 4, stack = 1MiB)", "thread stack"),
            ("thread.start(square, 4, core = -1)", "thread core"),
            ("thread.start(square, 4, name = 2)", "str"),
            ("thread.start(square, 4, name = \"a\", name = \"b\")", "supplied twice"),
            ("thread.start(square, name = \"a\", x = 2)", "precede thread options"),
        ]:
            with self.subTest(body=body):
                self.reject(self.worker + body, message)

    def test_linear_argument_cannot_escape(self):
        self.reject("""
linear(close) struct Handle { int id }
close(Handle h) { _ = destruct h }
worker(Handle h) { close(h) }
t = thread.start(worker, Handle(6))
join(t)
""", "cannot transfer")

    def test_reject_thread_effect(self):
        self.reject(self.worker + """
effects(alloc, io.write) main() {
    t = thread.start(square, 6)
    print(join(t))
}
""", "effect 'thread.spawn'")

    def test_reachable_code_selects_allocator(self):
        call = "t = thread.start(square, 3); print(join(t))"
        for body, threaded in [
            (call, True),
            ("if false { " + call + " }\nprint(9)", False),
            ("unused() { " + call + " }\nprint(9)", False),
        ]:
            with self.subTest(body=body):
                self.source(self.worker + body)
                asm = self.command("build", "--asm").stdout
                report = self.command("hints", "mem").stdout
                self.assertEqual(b"lwmalloc multithreaded" in report, threaded)
                self.assertEqual(b"lwmalloc single-threaded" in report, not threaded)
                self.assertEqual(b"\nrt_thread_start_words:" in asm, threaded)
                self.assertNotIn(b"\nrt_thread_start:",asm)
                self.assertEqual(b"\nrt_thread_join_words:" in asm, threaded)
                self.assertNotIn(b"\nrt_thread_join:",asm)
                self.assertEqual(b"lock " in asm, threaded)
                self.assertNotIn(b"cpuid", asm)
                self.assertNotIn(b"xgetbv", asm)
                self.assertEqual(self.command("run").stdout, b"9\n")

    def test_invalid_name_fails_before_worker_executes(self):
        self.source("""
worker() { print("unexpected") }
t = thread.start(worker, name = "0123456789abcdef")
join(t)
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"err at line 3: TooLong", result.stderr)

    def test_native_thread_options_accept_contiguous_names(self):
        self.source("""
noinline worker(int n) {return n+1}
noinline run(int n) {
    name="worker-"+str(n)
    t=thread.start(worker,n,name=name[1:7],stack=128KiB)
    return join(t)
}
print(run(7))
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"8\n")
        self.assertEqual(self.command("run").stdout,b"8\n")
        self.source(r"""
noinline worker() { print("unexpected") }
name="worker"+str(7)+"\0"
t=thread.start(worker,name=name)
join(t)
""")
        result=self.command("run","--no-cache",status=1)
        self.assertEqual(result.stdout,b"")
        self.assertIn(b"InvalidEncoding",result.stderr)

    def test_pin_to_allowed_cpu(self):
        cpu = min(os.sched_getaffinity(0))
        self.output(self.worker + f"t = thread.start(square, 7, core = {cpu})\nprint(join(t))", "49\n")

    def test_baseline_cpu_and_cache(self):
        source = self.worker + "t = thread.start(square, 14)\nprint(join(t))"
        qemu = os.environ.get("QS_QEMU")
        for cpu in (1, 3, 4):
            self.source(source)
            options = ["build", f"--target=v{cpu}", "--asm"]
            listing = self.command(*options).stdout
            image = (self.work / "main").read_bytes()
            self.assertEqual(self.command(*options).stdout, listing)
            self.assertEqual(self.command(*options, "--no-cache").stdout, listing)
            self.assertEqual((self.work / "main").read_bytes(), image)
            if qemu:
                run = subprocess.run([qemu, "-cpu", "qemu64", "./main"], cwd=self.work,
                                     capture_output=True, timeout=10)
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(run.stdout, b"196\n")

    def test_available_respects_process_affinity(self):
        self.source("#import <thread>\nprint(thread.available())")
        listing = self.command("build", "--asm").stdout
        self.assertNotIn(b"rt_thread_start", listing)
        self.assertNotIn(b"lock ", listing)
        workers = int(self.command("run").stdout)
        allowed = os.sched_getaffinity(0)
        self.assertGreaterEqual(workers, 1)
        self.assertLessEqual(workers, len(allowed))
        only = min(allowed)
        pinned = subprocess.run(["./main"], cwd=self.work, capture_output=True, timeout=10,
                                preexec_fn=lambda: os.sched_setaffinity(0, {only}))
        self.assertEqual(pinned.returncode, 0, pinned.stderr)
        self.assertEqual(pinned.stdout, b"1\n")

    def test_worker_observes_pinning(self):
        cpu = min(os.sched_getaffinity(0))
        self.output(f"""
worker() {{ return thread.available() }}
t = thread.start(worker, core = {cpu})
print(join(t))
""", "1\n")

    def test_deny_invalid_affinity_before_work(self):
        self.source("""
worker() { print("unexpected") }
t = thread.start(worker, core = 8191)
join(t)
""")
        if (os.cpu_count() or 1) >= 8192:
            self.skipTest("all representable CPU numbers could be accessible")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"err at line 3: Denied", result.stderr)

    def test_record_layouts_publish_managed_fields(self):
        source = """
dataclass Item { int n; str label }
worker(list(Item) source, int n) {
    for i in 0..7 {
        source[n].label = source[n].label + "!"
        source[n].n += i
    }
    source.append(Item(-1, "extra"))
    return source
}
LAYOUT items = [Item(i, "item" + str(i)) for i in 0..1024]
first = thread.start(worker, items, 42)
second = thread.start(worker, items, 42)
items[42].label = "parent"
a = join(first)
b = join(second)
print(items[42].label, a[42].label, b[42].n, a[-1].label, b.len())
"""
        for layout in ("aos", "soa", "aosoa(8)", "aosoa(line)"):
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), "parent item42!!!!!!!! 70 extra 1026\n")

    def test_scope_waits_for_entire_loop(self):
        self.output("""
worker() { print("worker") }
thread.scope {
    for i in 0..15 { thread.start(worker) }
}
print("done")
""", "worker\n" * 16 + "done\n")

    def test_nested_scopes(self):
        self.output("""
worker(str msg) { print(msg) }
thread.scope {
    thread.scope { thread.start(worker, "inner") }
    print("between")
    thread.start(worker, "outer")
}
print("done")
""", "inner\nbetween\nouter\ndone\n")

    def test_scope_closes_on_return_and_loop_exit(self):
        self.output("""
worker() { print("worker") }
parent() {
    thread.scope {
        thread.start(worker)
        return 3
    }
}
print(parent())
for i in 0..4 {
    thread.scope {
        thread.start(worker)
        if i == 2 { break }
        continue
    }
}
print("done")
""", "worker\n3\nworker\nworker\nworker\ndone\n")

    def test_scope_drops_large_results(self):
        self.output("""
worker(int n) { return [i for i in 0..n] }
thread.scope { for i in 0..15 { thread.start(worker, 100000 + i) } }
print("done")
""", "done\n")

    def test_scope_explicit_join(self):
        self.output(self.worker + """
thread.scope {
    t = thread.start(square, 2)
    print(join(t))
}
""", "4\n")

    def test_scope_observes_each_worker_failure(self):
        self.source("""
first() { err("first" + " failure") }
second() { panic("second") }
last() { print("last") }
thread.scope {
    thread.start(first)
    thread.start(second)
    thread.start(last)
}
print("unreached")
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"last\n")
        self.assertIn(b"first failure\nsecondary err", result.stderr)
        self.assertIn(b"Panicked", result.stderr)

    def test_scope_preserves_parent_failure(self):
        self.source("""
worker() { panic("secondary") }
thread.scope {
    thread.start(worker)
    panic("parent")
}
""")
        result = self.command("run", status=1)
        self.assertIn(b"panic at line 5: parent", result.stderr)
        self.assertIn(b"secondary err", result.stderr)
        self.assertIn(b"Panicked", result.stderr)

    def test_scope_dead_worker_does_not_require_cpu_features(self):
        self.source("""
#from <math> import popcount
worker(int x) { print(popcount(x)) }
thread.scope { if false { thread.start(worker, 7) } }
print(9)
""")
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"popcnt", asm)
        for instruction in (b"cpuid", b"xgetbv", b"rt_thread_", b"rt_group_"):
            self.assertNotIn(instruction, asm)
        self.assertEqual(self.command("run").stdout, b"9\n")
        if qemu := os.environ.get("QS_QEMU"):
            proc = subprocess.run([qemu, "-cpu", "qemu64", "./main"], cwd=self.work,
                                  timeout=10, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(proc.stdout, b"9\n")

    def test_scope_active_worker_keeps_cpu_guard(self):
        self.source("""
#from <math> import popcount
worker(int x) { print(popcount(x)) }
thread.scope { thread.start(worker, 7) }
""")
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"cpuid", asm)
        self.assertNotIn(b"xgetbv", asm)
        self.assertIn(b"popcnt", asm)
        if qemu := os.environ.get("QS_QEMU"):
            proc = subprocess.run([qemu, "-cpu", "qemu64,-popcnt", "./main"], cwd=self.work,
                                  timeout=10, capture_output=True)
            self.assertEqual(proc.returncode, 1, proc.stderr)
            self.assertIn(b"UnsupportedCpu", proc.stderr)
            self.assertEqual(proc.stdout, b"")

    def test_scope_heterogeneous_workers(self):
        source = ["worker" + str(i) + "() { return " + str(i) + " }" for i in range(10)]
        source += ["thread.scope {"] + [f"thread.start(worker{i})" for i in range(10)]
        source += ["}", 'print("done")']
        self.output("\n".join(source), "done\n")

    def test_parallel_print_keeps_each_row_together(self):
        self.source("""
worker(int id) {
    for i in 0..119 { print("row", id, i, [id, i], sep = "|") }
}
thread.scope {
    for n in 0..11 { thread.start(worker, n) }
}
print("done")
""")
        expected = {f"row|{n}|{i}|[{n}, {i}]" for n in range(12) for i in range(120)}
        for _ in range(3):
            result = self.command("run").stdout.decode().splitlines()
            self.assertEqual(result.pop(), "done")
            self.assertEqual(len(result), len(expected))
            self.assertEqual(set(result), expected)

    def test_literal_empty_end_releases_output_lock(self):
        self.source("""
worker(int id) {
    print("", end="")
    print(id, end="")
    print("", end="")
}
thread.scope { for n in 0..7 { thread.start(worker, n) } }
""")
        for _ in range(3):
            result = self.command("run")
            self.assertEqual(sorted(result.stdout), list(b"01234567"))
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_thread_print_whole_end:", asm)

    def test_parallel_read_preserves_buffered_lines(self):
        self.source("""
worker() {
    while true {
        line = read_line(stdin) ?? break
        print(line)
    }
}
thread.scope { for n in 0..7 { thread.start(worker) } }
""")
        lines = [f"{i}:" + chr(65 + i % 26) * (i % 17 + 30) for i in range(1400)]
        data = "\r\n".join(lines).encode()
        observed = self.command("run", stdin=data).stdout.decode().splitlines()
        self.assertEqual(sorted(observed), sorted(lines))

    def test_output_failure_releases_waiters(self):
        for expression in ('"hello", n', 'n, "hello"'):
            with self.subTest(expression=expression):
                self.source(f"""
worker(int n) {{ match print({expression}) {{ err(_) => {{}} }} }}
thread.scope {{ for n in 0..15 {{ thread.start(worker, n) }} }}
""")
                self.command("build")
                with open("/dev/full", "wb") as sink:
                    run = subprocess.run(["./main"], cwd=self.work, timeout=10, stdout=sink, stderr=subprocess.PIPE)
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(run.stderr, b"")

    def test_allocator_selection_does_not_link_worker_stubs(self):
        for setting, name in (("true", "multithreaded"), ("false", "single-threaded")):
            with self.subTest(setting=setting):
                self.output(f"""
#from <stdlib> import lwmalloc
apply (alloc = lwmalloc(threaded = {setting}))
a = [1, 2]
a.append(3)
print(a)
""", "[1, 2, 3]\n")
                hint = f"lwmalloc {name}   explicit threaded={setting}".encode()
                self.assertIn(hint, self.command("hints", "mem").stdout)
                asm = self.command("build", "--asm").stdout
                self.assertNotIn(b"\nrt_thread_start:", asm)
                self.assertNotIn(b"\nrt_thread_join:", asm)
                self.assertNotIn(b"\nrt_thread_start_words:", asm)
                self.assertNotIn(b"\nrt_thread_join_words:", asm)
                self.assertEqual(b"lock " in asm, setting == "true")
                self.assertNotIn(b"cpuid", asm)

    def test_reject_allocator_setting_conflicts(self):
        setting = "apply (alloc = lwmalloc(threaded = false))"
        call = "t = thread.start(square, 6); print(join(t))"
        for source in (setting + "\n" + self.worker + call, self.worker + setting + " { " + call + " }"):
            self.reject(source, "conflicts with reachable thread.spawn")
        self.reject(setting + " { print(1) }\n" + setting.replace("false", "true") + " { print(2) }",
                    "conflicting lwmalloc threading settings")
        for bad in ("0", '"true"', "1 == 1", "false, size = 10"):
            self.reject(setting.replace("false", bad) + "\nprint(1)", "lwmalloc expects")

    def test_test_entry_binds_workers_only_when_reachable(self):
        self.source(self.worker + """
test "threaded" { t = thread.start(square, 4); value = join(t); assert value == 16 }
test "plain" { assert square(5) == 25 }
print(10)
""")
        for option in ([], ["--no-cache"], []):
            result = self.command("test", *option)
            self.assertIn(b"PASS threaded", result.stdout)
            self.assertIn(b"PASS plain", result.stdout)
            self.assertNotIn(b"rt_thread_start", self.command("build", "--asm", *option).stdout)

    def test_runtime_assert_joins_worker(self):
        self.source(self.worker + """
test "join" {
    handle = thread.start(square, 7)
    assert join(handle) == 49
    assert join(thread.start(square, 3)) == 9
}
""")
        self.assertEqual(self.command("test").stdout, b"PASS join\n")


class LambdaWorkers(CompilerCase):
    def test_thread_start_runs_a_lambda_binding(self):
        self.output("""
let name = str(int.parse("41")) + "!"
let worker = (str to, int n = 2) { return name + to * n }
let a = thread.start(worker, "ab", name = "first")
let b = thread.start(worker, "c", n = 3)
print(join(a), thread.join(b))
""", "41!abab 41!ccc\n")

    def test_rejections(self):
        for source, message in [
            ("mut total = 0\nlet add = (int v) { total += v }\nlet a = thread.start(add, 2)\njoin(a)",
             "a borrowed pointer cannot escape to a worker"),
            ("let k = 2\nlet a = thread.start(k, 2)\njoin(a)", "expected a worker function or a lambda binding"),
            ("linear(close) struct Lease { int id }\nclose(Lease l) { _ = destruct l }\nlet lease = Lease(1)\n"
             "let done = () { close(lease) }\nlet a = thread.start(done)\njoin(a)",
             "cannot transfer borrowed, linear or scoped type 'Lease' to another thread"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
