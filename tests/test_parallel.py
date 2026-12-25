import json
import os
import subprocess

from support import CompilerCase, ROOT


class ParallelLoops(CompilerCase):
    def test_first_touch_large_fixed_array(self):
        self.output("""
int xs[10007] = 0
par for first_touch (i=0; i<xs.len(); i++) { xs[i] = i }
a=0
par for det(grain=17) i in 0..10006 reduce(+) { a += xs[i] }
print(a,xs.sum(),xs[-1])
""", "50065021 50065021 10006\n")

    def test_captured_scalar_and_signed_interval(self):
        self.output("""
long n=20
par for det(grain=2) i in -5000..5000 reduce(+) { n+=i }
print(n)
""", "20\n")

    def test_adaptive_then_static(self):
        self.output("""
int x[23003]
par for (grain=adaptive) i in 0..23002 { x[i]=i%23 }
par for (int i=1; i<x.len(); i+=1) { x[i] += 2 }
print(x[0],x[1],x[-1],x.sum())
""", "0 3 4 299007\n")

    def test_read_and_write_current_element(self):
        self.output("""
int x[4]=[1,2,3,4]
par for i in 1..3 { x[i] += x[i] }
print(x,sizeof x)
""", "[1, 4, 6, 8] 16\n")

    def test_continue(self):
        self.output("""
int xs[37]
par for i in 0..36 { if i%2==0 { continue }; xs[i] = 2*i }
print(xs.sum())
""", "648\n")

    def test_reversed_output(self):
        self.output("""
int x[4]=[1,2,3,4]
y = x[:]
par for i in 0..3 { y[i] += 9 }
print(y)
""", '[10, 11, 12, 13]\n')

    def test_inside_function(self):
        self.output("""
add(a) {
    out=0
    par for i in 0..a.len()-1 reduce(+) { out += a[i] }
    return out
}
print(add([1,2,3]),add([10,11]))
""", "6 21\n")

    def test_float_reduction(self):
        self.output("""
x = [0.5, 2.0, 3.5]
par for i in 0..2 { x[i] = x[i] * 2.0 }
s=0.25
par for det(grain=1) i in 0..2 reduce(+) { s+=x[i] }
print(x, s)
""", "[1.0, 4.0, 7.0] 12.25\n")

    def test_disjoint_byte_stores(self):
        self.output("""
x = [true, false, true]
par for i in 0..2 { x[i]=!x[i] }
print(x)
""", "[false, true, false]\n")

    def test_empty_inclusive_range(self):
        self.output("""
x = [1,2,3]
par for i in 9..3 { x[i] = i }
print(x)
""", "[1, 2, 3]\n")

    def test_reuse_pool_after_failure(self):
        self.output("""
reduce_it() {
    s=0
    par for det(grain=1) i in 0..127 reduce(+) {
        if i == 33 { assert false }
        s += floordiv(4,64-i)
    }
    return s
}
match reduce_it() { panic(e) => print(e) }
int x[9000]
par for i in 0..8999 { x[i]=i }
print(x[:3])
""", "AssertionFailed\n[0, 1, 2]\n")

    def test_float_output(self):
        self.output("""
double d[3]=[0.25,3.5,-1.5]
par for i in 0..2 { d[i]*=2 }
print(d)
""", "[0.5, 7.0, -3.0]\n")

    def test_pure_call(self):
        self.output("""
inc(int i){return i+1}
x=[0,0,0,0]
par for i in 0..3 { x[i]=inc(i) }
print(x)
""", "[1, 2, 3, 4]\n")

    def test_empty_reduction(self):
        self.output("""
s=123
par for i in 7..6 reduce(+) { s+=i }
print(s)
""", "123\n")

    def test_increment_assignment(self):
        self.output("""
int xs[40]
par for (i=0;i<xs.len();i+=1) { xs[i]=i }
print(xs.sum())
""", "780\n")

    def test_inclusive_limit_edges(self):
        self.output("""
work(int a,int b) {
    s=0
    par for det(grain=3) i in a..b reduce(+) { s++ }
    return s
}
print(work(2147483645,2147483647),work(-2147483648,-2147483646))
""", "3 3\n")

    def test_generic_kernel(self):
        self.output("""
work(xs) {
    par for i in 0..xs.len()-1 { xs[i]+=xs[i] }
    return xs
}
print(work([1,2]),work([2.0,2.5]))
""", "[2, 4] [4.0, 5.0]\n")

    def test_conditional_and_repeated_stores(self):
        self.output("""
int xs[19]
par for i in 0..18 {
    r = i%3
    if r==0 { xs[i] = 2 } else { xs[i] = 1 }
    xs[i] += 1
}
print(xs.sum())
""", "45\n")

    def test_explicit_bindings(self):
        self.output("""
let a = [1,2,3]
mut s = 0
par for i in 0..a.len()-1 reduce(+) { s += a[i] }
print(s)
""", "6\n")

    def test_long_reduction(self):
        self.output("""
long x = 1
par for i in 0..1099999 reduce(+) { x+=i }
print(x)
""", "604999450001\n")

    def test_alias_input_precedes_writes(self):
        self.output("""
x=[1,2,3]
y=x
par for i in 0..2 { x[i]=y[2-i] }
print(x)
""", "[3, 2, 1]\n")

    def test_multiple_passes(self):
        self.output("""
x = [1,2,3]
par for i in 0..2 { x[i]=i }
s=0
par for i in 0..2 reduce(+) { s += x[i] }
print(s,x)
""", "3 [0, 1, 2]\n")

    def test_empty_exclusive_range(self):
        self.output("""
x=[1,2,3]
par for (i=3; i<x.len(); i++) { x[i]=i }
print(x)
""", "[1, 2, 3]\n")

    def test_write_independent_copy(self):
        self.output("""
x = [1,2,3,4]
y = copy(x)
par for first_touch (i=0; i<x.len(); i++) { x[i] = y[3-i] + x[i] }
print(x,y)
""", "[5, 5, 5, 5] [1, 2, 3, 4]\n")

    def test_no_output(self):
        self.output("""
par for i in 1..100 { assert(i>0) }
print("ok")
""", "ok\n")

    def test_native_scalar_parallel_packets_and_pool_reuse(self):
        source="""
noinline work(int lo,int hi,int factor) {
    int64 total=10
    par for det(grain=3) i in lo..hi reduce(+) {total+=(int64)i*factor}
    return total
}
noinline average(int n) {
    double total=0.5
    par for det(grain=2) i in 1..n reduce(+) {total+=(double)i*0.5}
    return total
}
print(work(-20,20,2),work(3,2,7),work(1,32,3),average(200))
"""
        expected=b"10 10 1594 10050.5\n"
        for text in (source,source+"""
noinline legacy_output(list(int) x) {
    par for i in 0..8999 {x[i]=i}
    return x
}
x=legacy_output([0 for i in 0..8999])
print(x[8999],work(1,10,3))
""",source):
            self.source(text)
            mixed=text!=source
            self.assertEqual(self.command("run","--no-cache").stdout,expected+(b"8999 175\n" if mixed else b""))
            self.assertEqual(self.command("run").stdout,expected+(b"8999 175\n" if mixed else b""))
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"native scalar word packet"),2)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            listing=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_thread_parallel_words>",listing)
            if mixed: self.assertIn(b"<rt_thread_parallel>",listing)
            else: self.assertNotIn(b"<rt_thread_parallel>",listing)

    def test_native_read_only_parallel_spans(self):
        source="""
noinline reduce_pair(list(int) a,list(int) b,int factor) {
    int64 total=7
    par for det(grain=2) i in 0..a.len()-1 reduce(+) {
        total+=((int64)a[i]+b[i])*factor
    }
    return total
}
a=[1,2,3,4]
b=[5,6,7,8]
print(reduce_pair(a,b,2),reduce_pair(a[:0],b[:0],3),reduce_pair(a[1:3],b[1:3],1))
a[0]=99
print(a,b)
"""
        expected=b"79 7 25\n[99, 2, 3, 4] [5, 6, 7, 8]\n"
        for text in (source,source+"""
match reduce_pair([1,2,3],[1],1) {panic(e)=>print(e)}
print(reduce_pair([1,2],[3,4],1))
""",source):
            self.source(text)
            failed=text!=source
            output=expected+(b"OutOfBounds\n17\n" if failed else b"")
            self.assertEqual(self.command("run","--no-cache").stdout,output)
            self.assertEqual(self.command("run").stdout,output)
            report=self.command("lower").stdout
            self.assertIn(b"native scalar span packet",report)
            self.assertIn(b"typed argument frame ABI, packed list arguments",report)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if not failed:
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"<rt_thread_parallel_words>",listing)
                for generic in (b"<rt_thread_parallel>",b"<rt_view_words>",b"<rt_clone>"):
                    self.assertNotIn(generic,listing)

    def test_native_disjoint_parallel_output_spans(self):
        source="""
noinline work(int n,int factor) {
    a=[0 for i in 1..n]
    par for (i=0;i<a.len();i++) {a[i]=i*factor}
    return a.sum()
}
int xs[12000]
par for i in 0..11999 {xs[i]=i*2}
print(xs[0],xs[-1],xs.sum(),work(12000,2))
"""
        expected=b"0 23998 143988000 143988000\n"
        for flags in (("--no-cache",),(),("--numa","--no-cache")):
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,expected)
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"native disjoint output span"),2)
        self.assertIn(b"descriptor-free frame",report)
        self.assertEqual(report,self.command("lower","--no-cache").stdout)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_thread_parallel_output_words>",listing)
        self.assertNotIn(b"<rt_thread_parallel>",listing)
        self.assertNotIn(b"<rt_parallel_unique>",listing)
        self.output("""
noinline work(int n,bool bad) {
    a=[0 for i in 1..n]
    par for det(grain=64) (i=0;i<a.len();i++) {
        if bad && i==33 {assert false}
        a[i]=i
    }
    return a.sum()
}
match work(9001,true) {panic(e)=>print(e)}
print(work(9001,false))
""","AssertionFailed\n40504500\n")
        self.assertIn(b"native disjoint output span",self.command("lower").stdout)

    def test_parallel_output_preserves_live_scalar_snapshot(self):
        self.output("""
a=[1 for i in 0..9000]
before=a[:]
par for i in 0..9000 {a[i]=2}
print(before[0],a[0],before[-1],a[-1])
""","1 2 1 2\n")

    def test_native_fixed_parallel_snapshot_survives_logical_stack_drop(self):
        source="""
noinline work(int factor) {
    int xs[9000]
    par for i in 0..8999 {xs[i]=i*factor}
    print(xs[1:4])
}
for i in 1..4 {work(i)}
"""
        self.source(source)
        expected=b"[1, 2, 3]\n[2, 4, 6]\n[3, 6, 9]\n[4, 8, 12]\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower").stdout
        self.assertIn(b"native disjoint output span",report)
        self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_thread_parallel>",listing)
        self.output("""
int xs[9000]
before=xs[:3]
par for i in 0..8999 {xs[i]=i+1}
print(before,xs[:3])
""","[0, 0, 0] [1, 2, 3]\n")

    def test_native_parallel_read_captures_and_disjoint_output(self):
        self.source("""
a=[i%17 for i in 0..8999]
b=[i%11 for i in 0..8999]
out=[0 for i in 0..8999]
par for i in 0..8999 {out[i]=a[i]*2+b[i]}
print(out[0],out[1],out[-1],out.sum())
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"0 3 13 188921\n")
        self.assertIn(b"native disjoint output span",self.command("lower").stdout)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_thread_parallel_output_words>",listing)
        self.assertNotIn(b"<rt_thread_parallel>",listing)
        source="""
x=[i%17 for i in 0..8999]
y=copy(x)
par for i in 0..8999 {x[i]+=y[i]}
print(x[1],y[1],x[-1],y[-1])
"""
        for text in (source,source.replace("copy(x)","x[:]"),source):
            self.source(text)
            explicit=text==source
            self.assertEqual(self.command("run","--no-cache").stdout,b"2 1 12 6\n")
            self.assertEqual(self.command("run").stdout,b"2 1 12 6\n")
            report=self.command("lower").stdout
            self.assertIn(b"native disjoint output span",report)
            if not explicit: self.assertIn(b"statically selected independent scalar snapshot",report)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            listing=self.command("build","--asm","--no-cache").stdout
            self.assertNotIn(b"<rt_thread_parallel>",listing)
            self.assertNotIn(b"<rt_view_words>",listing)
        self.source("""
int x[9000]
for i in 0..8999 {x[i]=i%17}
y=x[:]
par for i in 0..8999 {x[i]+=y[i]}
print(x[1],y[1],x[-1],y[-1])
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"2 1 12 6\n")
        report=self.command("lower").stdout
        self.assertIn(b"native disjoint output span",report)
        self.assertIn(b"statically selected independent scalar snapshot",report)
        self.source("""
int x[4]=[1,2,3,4]
y=x[:]
par for i in 0..3 {x[i]+=y[i]}
print(x,y)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[2, 4, 6, 8] [1, 2, 3, 4]\n")
        report=self.command("lower").stdout
        self.assertIn(b"single chunk on caller, native disjoint output span",report)
        self.assertIn(b"statically selected independent scalar snapshot",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_parallel_unique>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)

    def test_parallel_snapshot_cross_chunk_permutation(self):
        for n,shift in ((7,3),(9001,4096)):
            initial=(f"int x[{n}]="+str(list(range(100,100+n))) if n<10 else
                     f"int x[{n}]\nfor i in 0..{n-1} {{x[i]=i+100}}")
            source=f"""
{initial}
y=x[:]
par for i in 0..{n-1} {{x[i]=y[(i+{shift})%{n}]}}
print(x,y)
"""
            expected=(str([100+(i+shift)%n for i in range(n)])+" "+str(list(range(100,100+n)))+"\n").encode()
            for text in (source,source.replace("x[:]","copy(x)")):
                self.source(text)
                self.assertEqual(self.command("run","--no-cache").stdout,expected)
                report=self.command("lower").stdout
                if text==source:
                    self.assertIn(b"native disjoint output span",report)
                    self.assertIn(b"independent scalar snapshot",report)
                    listing=self.command("build","--asm","--no-cache").stdout
                    self.assertNotIn(b"<rt_view_words>",listing)
                    self.assertNotIn(b"<rt_thread_parallel>",listing)

    def test_native_single_chunk_parallel_writable_snapshot(self):
        source="""
int x[4]=[1,2,3,4]
y=x[:]
par for i in 0..3 {y[i]+=9}
print(x,y)
"""
        expected=b"[1, 2, 3, 4] [10, 11, 12, 13]\n"
        for text in (source,source+"\nz=[1,2,3]\nprint(z)",source):
            self.source(text)
            suffix=b"[1, 2, 3]\n" if text!=source else b""
            self.assertEqual(self.command("run","--no-cache").stdout,expected+suffix)
            self.assertEqual(self.command("run").stdout,expected+suffix)
            report=self.command("lower").stdout
            self.assertIn(b"statically selected independent scalar snapshot",report)
            self.assertIn(b"single chunk on caller, native disjoint output span",report)
            self.assertNotIn(b"prepare unique output",report)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            listing=self.command("build","--asm","--no-cache").stdout
            for generic in (b"<rt_parallel_unique>",b"<rt_thread_parallel>",b"<rt_thread_parallel_output_words>",b"<rt_view_words>"):
                self.assertNotIn(generic,listing)
        self.source("""
int x[4]=[1,2,3,4]
par for i in 1..3 {x[i]+=x[i]}
print(x)
""")
        self.assertEqual(self.command("run").stdout,b"[1, 4, 6, 8]\n")
        self.assertIn(b"single chunk on caller, native disjoint output span",self.command("lower").stdout)

    def test_native_parallel_borrowed_inputs_and_owned_list_results(self):
        source="""
noinline scale(list(int) a,int factor) {
    out=[0 for x in a]
    par for (i=0;i<a.len();i++) {out[i]=a[i]*factor}
    return out
}
a=[1,2,3,4]
b=scale(a,2)
c=scale(a[1:3],3)
a[0]=77
b[0]=99
print(a,b,c)
"""
        fallback=source+"""
noinline relay(list(int) input) {return scale(input,4)}
print(relay([5,6]))
"""
        expected=b"[77, 2, 3, 4] [99, 4, 6, 8] [6, 9]\n"
        for text in (source,fallback,source):
            self.source(text)
            rejected=text==fallback
            output=expected+(b"[20, 24]\n" if rejected else b"")
            self.assertEqual(self.command("run","--no-cache").stdout,output)
            self.assertEqual(self.command("run").stdout,output)
            report=self.command("lower").stdout
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            if not rejected:
                self.assertEqual(report.count(b"packed list result, statically unique result owner"),2)
                self.assertIn(b"native disjoint output span",report)
                listing=self.command("build","--asm","--no-cache").stdout
                for generic in (b"<rt_thread_parallel>",b"<rt_view_words>",b"<rt_clone>"):
                    self.assertNotIn(generic,listing)

    def test_invalid_headers_and_dependencies(self):
        examples = [
            ("par for i in [1,2,3] { assert i>0 }",
             "counted index range"),
            ("par for i in 0..3 { i+=1 }",
             "cannot change the parallel loop index"),
            ("par for i in 0..3 { break }",
             "cannot exit a parallel loop early"),
            ("par for i in 0..3 { return }",
             "cannot exit a parallel loop early"),
            ("s=2\npar for i in 0..3 { s += i }",
             "loop-carried dependency"),
            ("s=2\npar for i in 0..3 reduce(+) { s += s+i }",
             "cannot read the partial result"),
            ("s=2\npar for i in 0..3 reduce(+) { s = i }",
             "requires a numeric +="),
            ("x=[1,2,3]\npar for i in 0..2 { x[0]=i }",
             "not disjoint"),
            ("x=[1,2,3]\npar for i in 0..2 { x[i]=x[2-i] }",
             "must use its own iteration index"),
            ("x=[1,2,3]\npar for i in 0..2 { x.append(i) }",
             "immutable binding"),
            ("x=[1,2,3]\ny=[1,2,3]\npar for i in 0..2 { x[i]=i; y[i]=i }",
             "more than one writable capture"),
            ("par for det(grain=adaptive) i in 0..5 { assert i!=9 }",
             "adaptive scheduling requires"),
            ("par for i in 0..3 reduce(+) { assert i!=9 }",
             "requires a shared accumulator"),
            ("par for grain=0 i in 0..3 { assert i!=9 }",
             "grain must be positive"),
            ("par for (i=0; i!=3; i++) { assert i!=9 }",
             "parallel condition"),
            ("par for (i=0; i<=3; i--) { assert i!=9 }",
             "must increase by one"),
            ("par for (i=0; i<=3; i+=2) { assert i!=9 }",
             "must increase by one"),
            ("par for first_touch i in 0..3 { assert i!=9 }",
             "requires a parallel array write"),
            ("par for (i=0; ;i++) { assert i!=9 }",
             "parallel condition"),
            ("let x=[1,2,3]\npar for i in 0..2 { x[i]=i }",
             "immutable binding"),
            ("x=[1,2,3]\npar for i in 0..2 { stream(x[i],i) }",
             "immutable binding"),
            ("par for i in 0..2 { panic(\"bad\") }",
             "custom failure payload"),
            ("par for i in 0..2 { for j in 0..1 { assert j>=0 } }",
             "nested loop"),
            ("f(){print(1)}\npar for i in 0..3 { f() }",
             "effect 'io.write'"),
            ("par for i in 0..3 { par for j in 0..3 { assert j>=i } }",
             "nested loop"),
            ("x=[1,2,3]\npar for i in 0..2 { x[-i]=i }",
             "not disjoint"),
            ("x=[1,2,3]\npar for i in 0..2 { x[i]+=1; x.sort() }",
             "must use its own iteration index"),
        ]
        for program, reason in examples:
            with self.subTest(program=program):
                self.reject(program, reason)

    def test_division_by_zero(self):
        self.fails("""
int xs[30]
par for (i=0;i<xs.len();i++) { xs[i] = floordiv(10,i) }
print(xs)
""", "DivisionByZero")

    def test_checked_add(self):
        self.fails("""
s=2147483647
par for i in 1..2 reduce(+) { s++ }
print(s)
""", "IntegerOverflow")

    def test_negative_index(self):
        self.fails("""
x=[1,2,3,4]
par for i in -1..1 { x[i]=i }
""", "OutOfBounds")

    def test_invalid_end(self):
        self.fails("""
x=[1,2,3]
par for i in 0..x.len() { x[i]=i }
""", "OutOfBounds")

    def test_unchanged_across_cpu_counts(self):
        self.source("""
double a[4097]
par for grain=adaptive i in 0..4096 {
    if i%4 == 0 { a[i]=1.0e18 }
    if i%4 == 1 { a[i]=1.0 }
    if i%4 == 2 { a[i]=-1.0e18 }
    if i%4 == 3 { a[i]=3.0 }
}
s=7.0
par for det(grain=19) i in 0..4095 reduce(+) { s+=a[i] }
print(s)
""")
        self.command("build")
        cpus = sorted(os.sched_getaffinity(0))
        data = [1.0e18, 1.0, -1.0e18, 3.0] * 1024
        expected = 7.0
        for start in range(0, len(data), 19):
            total = 0.0
            for value in data[start:start + 19]:
                total += value
            expected += total
        for count in sorted({1, min(2, len(cpus)), min(8, len(cpus))}):
            for attempt in range(4):
                with self.subTest(count=count, attempt=attempt):
                    proc = subprocess.run(["./main"], cwd=self.work, capture_output=True, timeout=10,
                                          preexec_fn=lambda: os.sched_setaffinity(0, cpus[:count]))
                    self.assertEqual(proc.returncode, 0, proc.stderr)
                    self.assertEqual(float(proc.stdout), expected)

    def test_dead_loop_omits_thread_helpers_and_cpu_probe(self):
        self.source("""
int x[8]
if false { par for i in 0..7 { x[i] = popcount(i) } }
print(x[6])
""")
        asm = self.command("build", "--target=v4", "--asm").stdout
        for name in (b"cpuid", b"xgetbv", b"rt_thread_"):
            self.assertNotIn(name, asm)
        self.assertEqual(self.command("run", "--target=v4").stdout, b"0\n")

    def test_real_kernel_limits_feature_requirement(self):
        for cpu in (1, 3, 4):
            with self.subTest(cpu=cpu):
                self.source("""
int x[8195]
par for (i=0; i<x.len(); i++) { x[i]=i+1 }
print(x[1024])
""")
                asm = self.command("build", f"--target=v{cpu}", "--asm").stdout
                self.assertIn(b"rt_thread_parallel_output_words:", asm)
                self.assertNotIn(b"rt_thread_parallel:", asm)
                self.assertNotIn(b"cpuid", asm)
                self.assertNotIn(b"xgetbv", asm)
                self.assertNotIn(b"rt_set:", asm)
                if qemu := os.environ.get("QS_QEMU"):
                    proc = subprocess.run([qemu, "-cpu", "qemu64", "./main"], cwd=self.work,
                                          timeout=10, capture_output=True)
                    self.assertEqual(proc.returncode, 0, proc.stderr)
                    self.assertEqual(proc.stdout, b"1025\n")

    def test_active_loop_feature_guard(self):
        self.source("""
x=[0,0,0,0]
par for i in 0..3 { x[i]=popcount(i) }
print(x[3])
""")
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"cpuid", asm)
        self.assertNotIn(b"xgetbv", asm)
        if qemu := os.environ.get("QS_QEMU"):
            proc = subprocess.run([qemu, "-cpu", "qemu64,-popcnt", "./main"], cwd=self.work,
                                  timeout=10, capture_output=True)
            self.assertEqual(proc.returncode, 1, proc.stderr)
            self.assertIn(b"UnsupportedCpu", proc.stderr)
            self.assertFalse(proc.stdout)

    def test_lower_stack_and_caching(self):
        self.source("""
x=[1,2,3,4]
par for i in 0..3 { x[i] += i }
s=5
par for det(grain=2) i in 0..3 reduce(+) { s+=x[i] }
print(x,s)
""")
        report = self.command("lower").stdout
        self.assertIn(b"disjoint indexed store", report)
        self.assertIn(b"deterministic grain 2, reduce(+)", report)
        stack = self.command("stack").stdout
        self.assertIn(b"main.par", stack)
        self.assertIn(b"recovery reserve", stack)
        self.assertEqual(self.command("run", "-j1").stdout, b"[1, 3, 5, 7] 21\n")
        self.assertEqual(self.command("run", "-j4").stdout, b"[1, 3, 5, 7] 21\n")
        self.assertEqual(self.command("lower").stdout, report)

    def test_coverage_across_lanes(self):
        self.source("""
test "multicore" {
    int xs[8195]
    par for det(grain=512) i in 0..8194 { xs[i]=i }
    assert xs[8194]==8194
}
""")
        self.assertIn(b"PASS multicore", self.command("test").stdout)
        report = self.command("cover").stdout
        self.assertIn(b"effect thread.spawn 1 exercised", report)
        self.assertIn(b"check ok 8195 exercised", report)

    def test_lazy_first_touch_keeps_unwritten_units_zero(self):
        self.source("""
int xs[12345]
int ys[4099]
par for first_touch i in 3..12342 {
    if i%2!=0 { xs[i]=i }
}
par for first_touch (i=0;i<ys.len();i++) { ys[i]=xs[i] }
print(xs[1],xs[3],xs[4096],xs[12343],xs[12344],ys[1],ys[3],ys[4097])
""")
        report = self.command("lower").stdout
        self.assertEqual(report.count(b"lazy zero"), 2)
        self.assertEqual(report.count(b"first touch"), 2)
        self.assertEqual(report.count(b"native disjoint output span"),2)
        self.assertEqual(self.command("run").stdout, b"0 3 0 0 0 0 3 4097\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_zero_native_array>",listing)
        self.assertNotIn(b"<rt_array>",listing)
        self.assertNotIn(b"<rt_thread_parallel>",listing)

    def test_native_lazy_fixed_array_zeroes_reused_frame(self):
        self.source("""
noinline work(int parity) {
    int xs[12345]
    par for first_touch i in 1..12343 {
        if i%2==parity {xs[i]=i}
    }
    print(xs[1],xs[2],xs[4096],xs[12344])
}
work(0)
work(1)
work(0)
""")
        expected=b"0 2 4096 0\n1 0 0 0\n0 2 4096 0\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--numa","--no-cache").stdout,expected)
        report=self.command("lower").stdout
        self.assertIn(b"lazy zero, descriptor-free frame",report)
        self.assertIn(b"first touch, native disjoint output span",report)

    def test_lazy_first_touch_skips_small_and_initialized_storage(self):
        self.source("""
int xs[512]
int ys[5]=[9,1,2,3,7]
par for first_touch i in 1..3 { xs[i]=i }
par for first_touch i in 1..3 { ys[i]+=xs[i] }
print(xs[4],ys)
""")
        self.assertNotIn(b"lazy zero", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"0 [9, 2, 4, 6, 7]\n")

    def test_guarded_writes_outside_array_range(self):
        self.output("""
x=[1,2,3]
par for i in -23..19 {
    if i>=0 && i<x.len() { x[i]=i }
}
print(x)
""", "[0, 1, 2]\n")

    def test_first_iteration_failure_precedes_later_invalid_index(self):
        self.fails("""
x=[1,2,3]
par for det(grain=1) i in 0..3 { x[i]=floordiv(10,i) }
""", "DivisionByZero")

    def test_explicit_and_queries_preserve_kernel_identity(self):
        program = """
int xs[12000] = 0
par for first_touch (i=0; i<xs.len(); i++) { xs[i] = i }
a=0
par for det(grain=17) i in 0..11999 reduce(+) { a += xs[i] }
print(a)
"""
        sql = "select caller,callee,callee_symbol from calls where caller = 'main' order by callee"
        self.source(program)
        edges = self.command("query", "--format=json", "-j1", sql).stdout
        self.assertEqual([r["callee"] for r in json.loads(edges)], ["main.par1", "main.par2"])
        self.assertEqual(self.command("query", "--format=json", "-j4", sql).stdout, edges)
        self.source("\n\n" + program)
        self.assertEqual(self.command("query", "--format=json", sql).stdout, edges)
        explicit = self.command("explicit", "--level=2").stdout
        self.source(explicit)
        self.assertEqual(self.command("run").stdout, b"71994000\n")
        self.assertEqual(self.command("query", "--format=json", sql).stdout, edges)

    def test_one_chunk_checked_reduction_omits_scheduler(self):
        self.source("""
s = 10
par for i in 1..100 reduce(+) { s += i }
print(s)
""")
        report = self.command("lower").stdout
        self.assertIn(b"single chunk on caller", report)
        asm = self.command("build", "--asm").stdout
        for instruction in (b"rt_thread_", b"rt_available", b"cpuid", b"xgetbv"):
            self.assertNotIn(instruction, asm)
        self.assertLess((self.work / "main").stat().st_size, 2048)
        self.assertEqual(self.command("run").stdout, b"5060\n")

    def test_one_chunk_preserves_grouping_before_initial_value(self):
        self.output("""
xs=[1,-1]
ys=[-1.0e18,1.0]
s=2147483647
d=1.0e18
par for det(grain=2) i in 0..1 reduce(+) { s+=xs[i] }
par for det(grain=2) i in 0..1 reduce(+) { d+=ys[i] }
print(s,d)
""", "2147483647 0.0\n")

    def test_one_chunk_overflows_before_merging(self):
        self.fails("""
xs=[2147483647,1]
s=-1
par for i in 0..1 reduce(+) { s+=xs[i] }
print(s)
""", "IntegerOverflow")

    def test_no_chunk_exclusive_underflow(self):
        self.source("""
s=6
par for (i=-2147483648; i < -2147483648; i++) reduce(+) { s+=popcount(i) }
print(s)
""")
        asm = self.command("build", "--asm").stdout
        self.assertNotIn(b"rt_thread_", asm)
        self.assertNotIn(b"cpuid", asm)
        self.assertEqual(self.command("run").stdout, b"6\n")

    def test_fixed_length_enables_no_thread_map(self):
        self.source("""
int xs[1025]
par for (i=0; i<xs.len(); i++) { xs[i]=i+1 }
print(xs[1024])
""")
        self.assertNotIn(b"rt_thread_", self.command("build", "--asm").stdout)
        self.assertEqual(self.command("run").stdout, b"1025\n")

    def test_nonempty_exclusive_negative_endpoint(self):
        self.output("""
s=123
par for (i=-4; i<0; i++) reduce(+) { s+=i }
print(s)
""", "113\n")

    def test_multistage_sensor_filter(self):
        data = [(i * 7919) % 4093 - 2046 for i in range(16001)]
        smooth = data.copy()
        for j in range(1, len(data) - 1):
            smooth[j] = (data[j - 1] + 2 * data[j] + data[j + 1]) // 4
        energy = sum(x * x for x in smooth)
        expected = f"{smooth[0]} {smooth[8000]} {smooth[-1]} {energy}\n".encode()
        self.source((ROOT / "tests/examples/parallel/smoothing.q").read_bytes())
        for cpu in (1, 3, 4):
            with self.subTest(cpu=cpu):
                result = self.command("run", "-Werror", f"--target=v{cpu}")
                self.assertEqual(result.stdout, expected)

    def test_reporting_batch_with_invalid_input(self):
        values = [(j * 457) % 5001 - 2500 for j in range(16083)]
        valid = [x for x in values if -2000 <= x <= 2000]
        rejected = len(values) - len(valid) + 3
        total = sum(max(0, x - 25) for x in valid)
        expected = f"{len(valid)} {rejected} {total}\n".encode()
        lines = b"invalid\n99999999999999999\n-\n" + "".join(f" {x} \n" for x in values).encode()
        self.source((ROOT / "tests/examples/parallel/batch.q").read_bytes())
        for cpu in (1, 3, 4):
            with self.subTest(cpu=cpu):
                result = self.command("run", "-Werror", f"--target=v{cpu}", stdin=lines)
                self.assertEqual(result.stdout, expected)
