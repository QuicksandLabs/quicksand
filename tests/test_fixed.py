import random
import subprocess

from support import CompilerCase


class FixedStorage(CompilerCase):
    def test_unique_fixed_arrays_use_direct_frame_without_descriptor(self):
        source = """
work(int index) {
    int values[9] = [2,4,6,8,10,12,14,16,18]
    values[index] = 99
    return values[index],values[-1],values.len()
}
print(work(3))
match work(9) { panic(e) => print(e) ok(v) => print(v) }
"""
        self.source(source)
        expected = b"(99, 18, 9)\nOutOfBounds\n"
        for target in ("x86-64-v1", "x86-64-v2", "x86-64-v3"):
            self.assertEqual(self.command("run","--target="+target).stdout, expected)
        lower = self.command("lower").stdout
        self.assertIn(b"descriptor-free frame", lower)
        self.assertIn(b"direct fixed-array store, no copy on write", lower)
        self.assertNotIn(b"copy on write", lower.replace(b"no copy on write",b""))
        self.assertEqual(self.command("run","--no-cache").stdout, expected)

    def test_small_fixed_ranges_build_independent_native_arrays(self):
        self.source("""
noinline work(int n) heap(0,static) {
    int values[4]=[n,n+1,n+2,n+3]
    int tail[2]=values[-2:]
    int clipped[3]=values[1:99]
    values[2]=77
    print(values,tail,clipped)
}
work(5)
""")
        expected=b"[5, 6, 77, 8] [7, 8] [6, 7, 8]\n"
        for target in ("x86-64-v1","x86-64-v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,expected)
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"descriptor-free frame"),3)
        listing=self.command("build","--asm","--no-cache").stdout
        for helper in (b"<rt_array>",b"<rt_view_words>",b"<rt_view_packed>",b"<rt_snapshot_unique_span>"):
            self.assertNotIn(helper,listing)
        self.assertIn(b"<rt_print_packed_i32>",listing)
        self.source("""
noinline wrong(int n) {
    int values[4]=[n,n+1,n+2,n+3]
    int tail[2]=values[1:]
    return tail[0]
}
match wrong(5) { ok(v) => print(v) panic(e) => print(e) }
""")
        self.assertEqual(self.command("run").stdout,b"OutOfBounds\n")

    def test_fixed_scalar_reverse_uses_direct_swaps_and_preserves_snapshots(self):
        self.source("""
noinline work(int n) heap(0,static) {
    int a[9]=[n,n+1,n+2,n+3,n+4,n+5,n+6,n+7,n+8]
    uint8 b[10]=[1,2,3,4,5,6,7,8,9,10]
    uint16 c[5]=[1,2,3,4,5]
    double d[3]=[1.25,2.5,3.75]
    int64 one[1]=[(int64)n]
    a.reverse()
    b.reverse()
    c.reverse()
    d.reverse()
    one.reverse()
    print(a,b,c,d,one)
}
work(3)
""")
        expected=b"[11, 10, 9, 8, 7, 6, 5, 4, 3] [10, 9, 8, 7, 6, 5, 4, 3, 2, 1] [5, 4, 3, 2, 1] [3.75, 2.5, 1.25] [3]\n"
        for target in ("x86-64-v1","x86-64-v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,expected)
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"direct fixed-array reverse, no owner header or allocation"),5)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_reverse",listing)
        self.assertNotIn(b"<rt_array>",listing)
        self.source("""
work(int n) {
    int values[4]=[n,n+1,n+2,n+3]
    saved=values[:]
    values.reverse()
    print(saved,values)
}
work(3)
""")
        self.assertEqual(self.command("run").stdout,b"[3, 4, 5, 6] [6, 5, 4, 3]\n")
        report=self.command("lower").stdout
        self.assertIn(b"statically selected independent scalar snapshot",report)
        self.assertIn(b"direct fixed-array reverse, no owner header or allocation",report)

    def test_fixed_scalar_sort_uses_raw_span_and_scratch_fallback(self):
        self.source("""
noinline work(int n) heap(0,static) {
    int a[7]=[n+4,n-1,n,n+3,n-2,n,n+10]
    int8 b[5]=[-1,2,-3,1,0]
    uint16 c[6]=[7,2,3,2,1,0]
    double d[4]=[2.5,-1.0,3.75,0.25]
    a.sort()
    b.sort()
    c.sort()
    d.sort()
    print(a,b,c,d)
}
work(3)
""")
        self.assertEqual(self.command("run").stdout,b"[1, 2, 3, 3, 6, 7, 13] [-3, -1, 0, 1, 2] [0, 1, 2, 2, 3, 7] [-1.0, 0.25, 2.5, 3.75]\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"direct fixed-array sort, native scalar cells and optional scratch"),4)
        listing=self.command("build","--asm","--no-cache").stdout
        for width in (8,16,32,64):
            self.assertIn(f"<rt_sort_scalar_span{width}>".encode(),listing)
            self.assertNotIn(f"<rt_sort{width}>".encode(),listing)
        self.assertNotIn(b"<rt_array>",listing)
        self.source("""
noinline work() heap(0) {
    uint16 values[4097]=0
    for i in 0..4096 { values[i]=(uint16)(4096-i) }
    values.sort()
    print(values[0],values[2048],values[-1],values.len())
}
work()
""")
        self.assertEqual(self.command("run").stdout,b"0 2048 4096 4097\n")
        self.assertIn(b"direct fixed-array sort, native scalar cells and optional scratch",self.command("lower").stdout)

    def test_fixed_scalar_ordering_generated_widths_and_lengths(self):
        rng=random.Random(20261225)
        types=("bool","int8","uint8","int16","uint16","int","uint32","int64","uint64","float","double")
        def literal(v): return str(v).lower()
        for ty in types:
            for count in (1,2,3,8,9,17,65):
                with self.subTest(type=ty,count=count):
                    values=[bool(rng.randrange(2)) if ty=="bool" else rng.randrange(-30,31)/4
                            if ty in ("float","double") else rng.randrange(0,100) if ty.startswith("uint")
                            else rng.randrange(-50,51) for _ in range(count)]
                    elements=",".join(map(literal,values))
                    self.source(f"work() {{ {ty} values[{count}]=[{elements}]; values.sort(); values.reverse(); print(values) }}\nwork()\n")
                    expected=("["+", ".join(map(literal,sorted(values,reverse=True)))+"]\n").encode()
                    self.assertEqual(self.command("run","--no-cache").stdout,expected)

    def test_direct_fixed_arrays_preserve_aliasing_and_reuse_loop_payload(self):
        self.source("""
work(int n) {
    mut int values[4] = [1,2,3,4]
    let held = values[1:]
    values[1] = n
    return held[0],values[1]
}
repeat() {
    int total = 0
    for i in 1..5 { int a[4] = [i,2,3,4]; total += a[0] }
    return total
}
print(work(99),repeat())
""")
        self.assertEqual(self.command("run").stdout,b"(2, 99) 15\n")
        self.assertEqual(self.command("run","--no-cache").stdout,b"(2, 99) 15\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"descriptor-free frame"),2)
        self.assertIn(b"statically selected independent scalar snapshot",report)
        self.assertIn(b"direct fixed-array store, no copy on write",report)
        self.assertNotIn(b"indexed store, copy on write",report)

    def test_loop_fixed_arrays_keep_readonly_copies_and_reject_escaping_generations(self):
        self.source("""
noinline local(int n) {
    mut int64 total=0
    for i in 1..n {
        if i % 3 == 0 { continue }
        let int values[3]=[i,2,3]
        let saved=values
        total += saved[0]+values.sum()
    }
    return total
}
noinline snapshots(int n) {
    list(int) last=[0,0,0]
    int total=0
    for i in 1..n {
        int values[3]=[i,2,3]
        total += last[0]
        last=values
    }
    return total,last[0]
}
noinline copy_on_write(int n) {
    mut int total=0
    for i in 1..n {
        mut int values[3]=[i,2,3]
        let saved=values
        values[0]=99
        total += saved[0]+values[0]
    }
    return total
}
print(local(6),snapshots(6),copy_on_write(6))
""")
        expected=b"44 (15, 6) 615\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"descriptor-free frame"),1)
        self.assertIn(b"read-only fixed-array alias, no payload copy",report)

    def test_expanded_readonly_fixed_array_failures_have_no_descriptor_calls(self):
        self.source("""
inline inspect(int xs[3], int at) { return xs[at]+xs.sum() }
noinline probe(int n, int at) {
    int values[3]=[n,2,3]
    return inspect(values,at)
}
print(probe(7,0))
match probe(7,3) { panic(e) => print(e) }
match probe(2147483647,0) { panic(e) => print(e) }
""")
        expected=b"19\nOutOfBounds\nIntegerOverflow\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower").stdout
        self.assertIn(b"noinline probe, typed argument frame ABI, register scalar result",report)
        asm=self.command("build","--asm","--no-cache").stdout
        import re
        body=re.split(rb"\n[A-Za-z_][A-Za-z_0-9]*:\n",asm.split(b"\nprobe:\n",1)[1],maxsplit=1)[0]
        for helper in (b"rt_drop",b"rt_copy",b"rt_move",b"rt_sum_i32",b"rt_reserve_default",b"rt_enter"):
            self.assertNotIn(b"<"+helper+b">",body)

    def test_direct_fixed_array_reductions_and_searches(self):
        self.source("""
inspect(int n) {
    int values[4] = [n,4,4,8]
    return values.sum(),values.min() ?? 0,values.max() ?? 0,values.count(4),
           values.index(n) ?? -1,4 in values,9 not in values
}
flags() {
    bool values[4] = [true,false,true,true]
    return values.count(true),values.index(false) ?? -1,false in values
}
print(inspect(3),inspect(9),flags())
""")
        expected = b"(19, 3, 8, 2, 0, true, true) (25, 4, 9, 2, 0, true, false) (3, 1, true)\n"
        for version in ("v1", "v2", "v3"):
            self.assertEqual(self.command("run","--target="+version).stdout,expected)
        report = self.command("lower").stdout
        self.assertIn(b"direct fixed-array span",report)
        self.assertIn(b"direct fixed-array count",report)
        self.assertIn(b"direct fixed-array index",report)
        self.assertIn(b"direct fixed-array membership",report)

    def test_direct_fixed_array_checked_overflow_and_signed_zero(self):
        self.source("""
sum(int n) {
    int values[2] = [n,1]
    return values.sum()
}
floats(double x) {
    double values[3] = [x,0.0,2.5]
    return values.sum(),values.min() ?? 99.0,values.count(0.0)
}
match sum(2147483647) { panic(e) => print(e) ok(v) => print(v) }
print(sum(8),floats(-0.0))
""")
        self.assertEqual(self.command("run").stdout,b"IntegerOverflow\n9 (2.5, -0.0, 2)\n")
        self.assertIn(b"direct fixed-array span",self.command("lower").stdout)

    def test_fixed_array_read_only_borrow_then_mutation_and_fallback(self):
        self.source("""
noinline inspect(int xs[4]) { return xs[0]+xs.sum() }
noinline dynamic(list(int) xs) { return xs[0]+xs.len() }
noinline change(int xs[4]) { xs[0]=99; return xs[0] }
work(int n) {
    int values[4]=[n,2,3,4]
    result = inspect(values)+dynamic(values)
    values[0] = n+1
    return result,values[0]
}
fallback(int n) {
    int values[4]=[n,2,3,4]
    return change(values),values[0]
}
print(work(9),fallback(9))
""")
        expected = b"(40, 10) (99, 9)\n"
        for version in ("v1", "v2", "v3"):
            self.assertEqual(self.command("run","--target="+version).stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report = self.command("lower").stdout
        self.assertIn(b"noinline inspect, typed argument frame ABI, packed list arguments",report)
        self.assertIn(b"noinline dynamic, typed argument frame ABI, packed list arguments",report)
        self.assertIn(b"direct fixed-array store, no copy on write",report)
        self.assertEqual(report.count(b"descriptor-free frame"),1)

    def test_fixed_array_borrow_with_other_strided_callers(self):
        self.source("""
noinline gather(list(int) xs) { return xs[0]+xs[-1],xs.len() }
local(int n) {
    int xs[5] = [n,2,3,4,5]
    return gather(xs)
}
strided(list(int) xs) { return gather(xs[:]) }
print(local(9),strided([1,2,3,4,5,6,7]))
""")
        expected = b'(14, 5) (8, 7)\n'
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report = self.command("lower").stdout
        self.assertIn(b"descriptor-free frame",report)
        self.assertNotIn(b"packed dynamic length/stride",report)

    def test_pointer_only_fixed_argument_packets_mixed_and_forwarded(self):
        self.source("""
noinline fold(int left[3], int scale, list(int) tail, int right[2]) {
    int total = 0
    for item in left { total += item }
    return total*scale + tail.sum() + right[-1] + right.len()
}
noinline relay(int left[3], list(int) tail, int right[2]) { return fold(left,2,tail,right) }
noinline lookup(int xs[3], int n) { return xs[n],xs.count(2),xs.min() ?? -1 }
noinline view(int xs[3]) { return xs[:].sum() }
work(list(int) unknown, int n) {
    int left[3]=[n,2,3]
    int right[2]=[8,n+1]
    print(relay(left,unknown,right),lookup(left,2),view(left))
    match lookup(left,3) { panic(e) => print(e) ok(v) => print(v) }
}
work([4,5],7)
""")
        expected=b"43 (3, 1, 2) 12\nOutOfBounds\n"
        for version in ("v1","v2","v3"):
            self.assertEqual(self.command("run","--target="+version).stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report=self.command("lower").stdout
        for name in (b"fold",b"relay",b"lookup"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, packed list arguments, pointer-only fixed array arguments",report)
        self.assertNotIn(b"noinline view, typed argument frame ABI, packed list arguments, pointer-only",report)

    def test_pointer_only_fixed_generic_size_guard_and_cache(self):
        source="""
generic N
noinline measure(int xs[N]) { return xs[-1]+N }
noinline exact(int xs[3]) { return xs[1]+xs.len() }
run(list(int) xs) { return exact(xs) }
work(int n) {
    int xs[4]=[1,2,3,n]
    return measure(xs)
}
print(work(7),run([1,2,3]))
match run([1,2]) { panic(e) => print(e) ok(v) => print(v) }
"""
        expected=b"11 5\nOutOfBounds\n"
        self.source(source)
        self.assertEqual(self.command("run").stdout,expected)
        report=self.command("lower").stdout
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments, pointer-only",report)
        self.assertIn(b"noinline exact, typed argument frame ABI, packed list arguments, pointer-only",report)
        self.source(source.replace("xs[-1]+N","xs[0]+N"))
        changed=b"5 5\nOutOfBounds\n"
        self.assertEqual(self.command("run").stdout,changed)
        self.command("build")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),image)
        self.assertEqual(self.command("run","--no-cache").stdout,changed)

    def test_fixed_borrow_search_uses_computed_needle_before_helper_arguments(self):
        self.source("""
noinline inspect(int values[5]) {
    return values[0],values.sum(),values[2],values.count(values[2]),
           values.index(values[2]) ?? -1,values[3] in values
}
noinline sample(int n) {
    int values[5]=[n,n+1,n+2,n+3,n+4]
    return inspect(values)
}
print(sample(1),sample(2))
""")
        expected=b"(1, 15, 3, 1, 2, true) (2, 20, 4, 1, 2, true)\n"
        for version in ("v1","v2","v3"):
            self.assertEqual(self.command("run","--target="+version).stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertIn(b"pointer-only fixed array arguments",self.command("lower").stdout)

    def test_fixed_array_raw_span_comparisons_and_escape_fallback(self):
        self.source("""
local(int n) {
    int a[3]=[n,2,3]
    int b[3]=[1,2,3]
    return a==b,a!=b,b==a
}
fallback(int n) {
    mut int a[3]=[n,2,3]
    let held=a[:]
    mut int b[3]=[1,2,3]
    let result=a==b
    a[0]=9
    return result,held[0],a[0]
}
print(local(1),local(2),fallback(1))
""")
        expected=b"(true, false, true) (false, true, false) (true, 1, 9)\n"
        for version in ("v1","v2","v3"):
            self.assertEqual(self.command("run","--target="+version).stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report=self.command("lower").stdout
        self.assertIn(b"direct fixed-array comparison",report)
        self.assertEqual(report.count(b"descriptor-free frame"),4)
        self.assertIn(b"statically selected independent scalar snapshot",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_compare_cc_i32>",listing)
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)

    def test_fixed_and_dynamic_borrowed_span_pair_comparisons(self):
        self.source("""
noinline fixed(int a[3],int b[3]) { return a==b,a!=b }
noinline dynamic(list(int) a,list(int) b) { return a==b,a!=b,b==a }
work(int n) {
    int a[3]=[n,2,3]
    int b[3]=[1,2,3]
    return fixed(a,b),dynamic(a,b)
}
strided(list(int) a,list(int) b) { return dynamic(a[:],b[1:]) }
print(work(1),strided([1,2,3,4,5],[0,5,0,3,0,1]))
""")
        expected=b'((true, false), (true, false, true)) (false, true, false)\n'
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report=self.command("lower").stdout
        self.assertIn(b"noinline fixed, typed argument frame ABI, packed list arguments, pointer-only fixed array arguments",report)
        self.assertIn(b"typed borrowed scalar span comparison",report)
        self.assertNotIn(b"packed dynamic length/stride",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_compare_cc_i32>",listing)
        self.assertNotIn(b"<rt_compare_ss_i32>",listing)
    def test_inline_fixed_integer_sums_check_every_lane_and_intermediate(self):
        for ty, maximum in (("int8","127"),("uint8","255"),("int16","32767"),
                            ("uint16","65535"),("int","2147483647"),
                            ("uint32","4294967295"),("int64","9223372036854775807"),
                            ("uint64","18446744073709551615")):
            with self.subTest(ty=ty):
                source=f"""
noinline sum({ty} xs[3]) {{ return xs.sum() }}
work({ty} n) {{
    {ty} xs[3]=[n,1,0]
    return sum(xs),xs.sum()
}}
print(work(2))
match work({maximum}) {{ panic(e) => print(e) ok(v) => print(v) }}
"""
                self.source(source)
                self.assertEqual(self.command("run").stdout,b"(3, 3)\nIntegerOverflow\n")
                self.assertEqual(self.command("run","--no-cache").stdout,b"(3, 3)\nIntegerOverflow\n")
                report=self.command("lower").stdout
                self.assertGreaterEqual(report.count(b"inline fixed extent"),2)

    def test_inline_fixed_signed_and_wrapping_sums_keep_original_order(self):
        self.source("""
noinline negative(int8 n) {
    int8 xs[3]=[n,-1,1]
    return xs.sum()
}
noinline wrap_sum(wrap int8 n) {
    wrap int8 xs[3]=[n,100,100]
    return xs.sum()
}
print(negative(-126),wrap_sum(100))
match negative(-128) { panic(e) => print(e) ok(v) => print(v) }
""")
        expected=b"-126 44\nIntegerOverflow\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertGreaterEqual(self.command("lower").stdout.count(b"inline fixed extent"),2)

    def test_inline_fixed_borrowed_leaf_does_not_register_runtime_frame(self):
        self.source("""
noinline inspect(int xs[5]) { return xs.sum()+xs.count(xs[2]) }
work(int n) {
    int xs[5]=[n,n+1,n+2,n+3,n+4]
    return inspect(xs)
}
print(work(2))
""")
        self.assertEqual(self.command("run").stdout,b"21\n")
        asm=self.command("build","--asm","--no-cache").stdout.split(b"inspect:\n",1)[1]
        import re
        body=re.split(rb"(?m)^\w+:\n",asm,maxsplit=1)[0]
        self.assertNotIn(b"<rt_reserve_default>",body)
        self.assertNotIn(b"<rt_sum_packed_i32>",body)
        self.assertNotIn(b"<rt_count_packed_i32>",body)
        self.assertNotIn(b"<rt_stack_probe>",body)
        self.assertIn(b"statically bounded stack guard",self.command("stack").stdout)

    def test_register_result_forwarding_keeps_callee_failure_and_avoids_republication(self):
        self.source("""
noinline read(int xs[4], int index) { return xs[index] }
noinline relay(int xs[4], int index) { return read(xs,index) }
work(int index) {
    int values[4]=[4,7,9,12]
    return relay(values,index)
}
print(work(2))
match work(4) { panic(e) => print(e) ok(v) => print(v) }
print(work(3))
""")
        expected=b"9\nOutOfBounds\n12\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        # The private relay's successful return is the read's RDX word.
        # Its non-handling failure is the read's RAX status.
        import re
        asm=self.command("build","--asm","--no-cache").stdout
        relay=re.split(rb"(?m)^\w+:\n",asm.split(b"relay:\n",1)[1],maxsplit=1)[0]
        after=relay.split(b"<read>",1)[1].split(b"ret",1)[0]
        self.assertNotIn(b"test eax, eax",after)
        self.assertNotRegex(after,rb"mov qword \[[^\n]+\], rdx")

    def test_small_typed_register_packets_preserve_argument_order_and_span_words(self):
        self.source("""
noinline read_fixed(int xs[4]) { return xs[1]+xs[3] }
noinline left(int n, int xs[4]) { return n+xs[0] }
noinline right(int xs[4], int n) { return xs[3]-n }
noinline both(int xs[4], int ys[4]) { return xs[0]+ys[3] }
noinline scalar_pair(int a, int b) { int values[2]=[a,b]; return values.sum() }
noinline span(list(int) xs) { return xs[0] }
work(int n) {
    int xs[4]=[n,2,3,4]
    int ys[4]=[n,2,3,4]
    return read_fixed(xs),left(n+1,xs),right(ys,n+2),both(xs,ys),scalar_pair(n,n+1)
}
print(work(7))
xs = [2,3,4,5,6,7,8]
print(span(xs[:]),span(xs[:3]))
match span(xs[:0]) { panic(e) => print(e) ok(v) => print(v) }
print(span(xs[:]))
""")
        expected=b'(6, 15, -5, 11, 15)\n2 2\nOutOfBounds\n2\n'
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        import re
        report=self.command("lower").stdout
        for name in (b"read_fixed",b"left",b"right",b"both",b"scalar_pair",b"span"):
            words=b"1" if name==b"read_fixed" else b"2"
            self.assertRegex(report,rb"noinline "+name+rb", typed argument frame ABI[^\n]*, "+words+rb"-word register arguments")

    def test_typed_call_register_results_preserve_scalar_bits_and_failure(self):
        self.source("""
noinline read_long(int64 xs[2], int index) { return xs[index] }
noinline read_float(double xs[2], int index) { return xs[index] }
noinline read_flag(bool xs[2], int index) { return xs[index] }
work(int index) {
    int64 xs[2] = [-9223372036854775807,9223372036854775807]
    double ys[2] = [-0.0,3.5]
    bool zs[2] = [true,false]
    return read_long(xs,index),read_float(ys,index),read_flag(zs,index)
}
print(work(0),work(1))
match work(2) { panic(e) => print(e) ok(v) => print(v) }
print(work(0))
""")
        expected=b'(-9223372036854775807, -0.0, true) (9223372036854775807, 3.5, false)\nOutOfBounds\n(-9223372036854775807, -0.0, true)\n'
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        lower=self.command("lower").stdout
        for name in (b"read_long",b"read_float",b"read_flag"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, packed list arguments, pointer-only fixed array arguments, register scalar result",lower)

    def test_directly_accounted_fixed_call_frames_respect_nested_stack_ceiling(self):
        source="""
noinline inspect(int xs[5]) { return xs.sum()+xs.count(xs[2]) }
noinline sample(int n) {
    int xs[5]=[n,n+1,n+2,n+3,n+4]
    return inspect(xs)
}
noinline relay(int n) { return sample(n)+1 }
outer(int n) stack(LIMIT) { return relay(n) }
match outer(2) { ok(v) => print(v) panic(e) => print(e) }
print(relay(3))
"""
        self.source(source.replace("LIMIT","4096"))
        import re
        report=self.command("stack").stdout.decode()
        sizes={name:int(n) for name,n in re.findall(r"(?m)^(\w+): frame (\d+) bytes",report)}
        self.assertIn("directly accounted native frame",report)
        boundary=sum(sizes[name] for name in ("inspect","sample","relay","outer"))
        for extra in (0,-1,1):
            with self.subTest(extra=extra):
                self.source(source.replace("LIMIT",str(boundary+extra)))
                expected=b"22\n27\n" if extra>=0 else b"StackOverflow\n27\n"
                self.assertEqual(self.command("run").stdout,expected)
                self.assertEqual(self.command("run","--no-cache").stdout,expected)
        asm=self.command("build","--asm","--no-cache").stdout
        for name in (b"sample",b"relay"):
            body=re.split(rb"(?m)^\w+:\n",asm.split(name+b":\n",1)[1],maxsplit=1)[0]
            self.assertNotIn(b"<rt_reserve_default>",body)
            self.assertIn(b"<rt_stack_probe>",body)

    def test_directly_accounted_frame_restores_stack_after_propagated_failure(self):
        self.source("""
noinline sum(int xs[3]) { return xs.sum() }
noinline sample(int n) {
    int xs[3] = [n,1,0]
    return sum(xs)
}
noinline relay(int n) { return sample(n)+1 }
match relay(2147483647) { panic(e) => print(e) ok(v) => print(v) }
match relay(2147483646) { panic(e) => print(e) ok(v) => print(v) }
print(relay(4))
""")
        expected=b"IntegerOverflow\nIntegerOverflow\n6\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        self.assertIn(b"directly accounted native frame",self.command("stack").stdout)

    def test_static_stack_proof_keeps_guards_when_any_dynamic_ceiling_exists(self):
        source="""
noinline inspect(int xs[3]) { return xs.sum() }
noinline sample(int n) {
    int xs[3]=[n,1,2]
    return inspect(xs)
}
print(sample(4))
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"7\n")
        self.assertIn(b"statically bounded stack guard",self.command("stack").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_stack_probe>",asm)
        import re
        body=re.split(rb"(?m)^\w+:\n",asm.split(b"sample:\n",1)[1],maxsplit=1)[0]
        self.assertNotRegex(body,rb"(?:add|sub) qword \[r12\+0x20\]")
        self.source(source.replace("print(sample(4))",
                                  "outer(int n) stack(1) { return sample(n) }\nmatch outer(4) { panic(e) => print(e) ok(v) => print(v) }"))
        self.assertEqual(self.command("run").stdout,b"StackOverflow\n")
        self.assertNotIn(b"statically bounded stack guard",self.command("stack").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_stack_probe>",asm)
        body=re.split(rb"(?m)^\w+:\n",asm.split(b"sample:\n",1)[1],maxsplit=1)[0]
        self.assertRegex(body,rb"add qword \[r12\+0x20\]")
        self.assertRegex(body,rb"sub qword \[r12\+0x20\]")

    def test_direct_fixed_leaf_with_no_arguments_still_reserves_its_payload(self):
        self.source("""
local() {
    int values[258] = 0
    return sizeof values,values[257]
}
print(local())
""")
        self.assertEqual(self.command("run").stdout,b"(1032, 0)\n")
        self.assertEqual(self.command("run","--no-cache").stdout,b"(1032, 0)\n")
        self.assertIn(b"descriptor-free frame",self.command("lower").stdout)

    def test_native_initialization_of_scalars_and_zeroes(self):
        cases = [
            ("bool", "true, false, true"),
            ("int8", "-128, -2, 127"),
            ("uint8", "0, 128, 255"),
            ("int16", "-32768, -257, 32767"),
            ("uint16", "0, 32768, 65535"),
            ("int", "-2147483648, 0, 2147483647"),
            ("uint32", "0, 2147483648, 4294967295"),
            ("int64", "-9223372036854775808, 0, 9223372036854775807"),
            ("uint64", "0, 9223372036854775808, 18446744073709551615"),
            ("float", "1.25, 2.5, 0.125"),
            ("double", "1.25, 2.5, 0.125"),
        ]
        for ty, args in cases:
            with self.subTest(ty=ty):
                zero = "false" if ty == "bool" else "0.0" if ty in {"float", "double"} else "0"
                self.output(f"{ty} xs[3] = [{args}]\n{ty} pad[257]\nprint(xs, pad[0], pad[-1])",
                            f"[{args}] {zero} {zero}\n")
                lower = self.command("lower").stdout
                self.assertIn(b"inline stack storage, packed stores", lower)
                self.assertIn(b"inline stack storage, zero fill", lower)
                self.assertNotIn(b"rt_array", lower)
                code = self.command("build", "--asm").stdout
                self.assertIn(b"rep stosq", code)
                self.assertNotIn(b"<rt_array>", code)
                self.assertNotIn(b"<rt_push_bits>", code)

    def test_native_initialization_does_not_clobber_live_parameters(self):
        self.source("""
inline work(int a, int b, int c, int d) heap(0, static) {
    int x[5] = [d, a, a, b, c]
    int large[257]
    large[a] = a + d
    int y[5] = [a + 1, c - 2, d * 3, b + a, x[0]]
    return (x.sum(), y.sum(), large[a], a, b, c, d)
}
unroll(3) for i in 1..3 { print(work(i, i + 1, i + 2, i + 3)) }
""")
        expected = b"(11, 22, 5, 1, 2, 3, 4)\n(16, 30, 7, 2, 3, 4, 5)\n(21, 38, 9, 3, 4, 5, 6)\n"
        for version in ("v1", "v2", "v3"):
            with self.subTest(version=version):
                self.assertEqual(self.command("run", "--target=" + version).stdout, expected)

    def test_large_literal_and_escaping_packed_initialization(self):
        args = ", ".join(map(str, range(65)))
        self.output(f"""
make(int x) {{
    int xs[4] = [x, x + 1, x + 2, x + 3]
    return xs[1:]
}}
int wide[65] = [{args}]
print(wide[0], wide[64], wide.sum(), make(3), make(9))
""", "0 64 2080 [4, 5, 6] [10, 11, 12]\n")
        self.assertIn(b"escaping heap", self.command("lower").stdout)

    def test_zeroed_character_buffer_and_padding(self):
        self.output(r"""
char blank[16]
char name[16] = "a\x00b"
print(sizeof name, alignof name, name.len(), sizeof name[2:])
print(blank[0], blank[-1], name[0], name[1], name[2], name[3], name[-1])
""", "16 1 16 32\n0 0 97 0 98 0 0\n")

    def test_constant_count_zero_fill_and_native_loop(self):
        self.output("""
work() heap(0, static) {
    const n = 257
    int xs[n + 1] = 0
    for i in 0..n { xs[i] = i * 2 }
    return (sizeof xs, alignof xs, xs.len(), xs.sum(), xs[-1])
}
print(work())
""", "(1032, 4, 258, 66306, 514)\n")

    def test_typed_literals_and_strided_snapshots(self):
        self.output("""
int xs[4] = [1, 2, 3, 4]
int copy_xs[3] = xs[1:4]
xs[1] += 10
double ys[3] = [1.5, 2, 3.25]
ys.reverse()
print(xs, copy_xs, xs[1:3], ys, sizeof ys, alignof ys)
""", "[1, 12, 3, 4] [2, 3, 4] [12, 3] [3.25, 2.0, 1.5] 24 8\n")

    def test_fixed_copy_values_do_not_share_mutable_storage(self):
        self.output("""
work() heap(0, static) {
    char name[16] = "hello"
    other = name
    last = copy(name)
    name[0] = 72
    other[1] = 65
    last[2] = 33
    return (sizeof other, name[0], other[0], name[1], other[1], name[2], last[2])
}
print(work())
""", "(16, 72, 104, 101, 65, 108, 33)\n")

    def test_fixed_text_capacity_byte_edits_and_reassignment(self):
        self.output("""
mutable(str)[16] word = "hello"
word[0] = 72
print(word, sizeof word, alignof word, word.len())
word = "ok"
print(word)
""", "Hello 32 8 5\nok\n")

    def test_utf16_units_and_utf8_validity(self):
        self.output("""
utf16[4] wide = utf16("A🙂Z")
utf8[6] narrow = utf8("A🙂Z")
print(wide.len(), narrow.len(), sizeof wide, sizeof narrow, wide[0], narrow[0])
""", "4 6 24 16 65 65\n")

    def test_zero_allocation_views_and_cross_call_bounds(self):
        self.output("""
take(list(int) xs) { return xs[0] }
work() heap(0, static) {
    int xs[3] = [1, 2, 3]
    xs[-1] = 7
    return take(xs) + xs[:][0]
}
print(work())
""", '2\n')
        lower = self.command("lower").stdout
        self.assertIn(b"fixed list(int), 3 units, inline stack storage", lower)
        self.assertIn(b"indexed load  proved OutOfBounds", lower)
        self.assertIn(b"statically selected borrowed scalar snapshot", lower)
        self.assertNotIn(b"statically selected independent scalar snapshot", lower)

    def test_bounded_interpolation_into_fixed_strings(self):
        self.output("""
work(int n) heap(0, static) {
    int values[3] = [n, -2147483648, 2147483647]
    str[8] word = "example!"
    str[64] result = f"{word} {values} {n}"
    return result.len()
}
print(work(-2147483648))
""", "59\n")

    def test_loop_cleanup_continue_and_break(self):
        self.output("""
run(int n) heap(0) {
    total = 0
    for i in 1..n {
        int xs[3] = [i, i + 1, i + 2]
        if i == 5 { continue }
        if i == 900 { break }
        total += xs[-1]
    }
    return total
}
print(run(1000), run(1000))
""", "406341 406341\n")

    def test_managed_arrays_release_elements_on_each_iteration(self):
        self.output("""
work() heap(2048) {
    for i in 1..3000 {
        str names[3] = ["A" * (1 + i % 5), "B", "C"]
        names[1] = names[0]
        assert names[1].len() == 1 + i % 5
    }
}
work()
print("end")
""", "end\n")

    def test_runtime_size_mismatch_stops_before_following_effects(self):
        self.fails("""
convert(list(int) raw) {
    int xs[3] = raw
    print(xs)
}
convert([1, 2])
""", "OutOfBounds")
        self.fails('take(str text) {str[2] s = text; print(s)}\ntake("abc")', "OutOfBounds")
        self.fails('int xs[1]=[8]\nxs, x = ([1,2], 3)\nprint(xs, x)', "OutOfBounds")

    def test_wrong_shape_and_resize_rejections(self):
        for code, message in [
            ("char name[0]", "positive constant integer"),
            ("char name[-1]", "positive constant integer"),
            ("char name[true]", "positive constant integer"),
            ("f(int n) {int a[n]; return a[0]}\nprint(f(2))", "constant expression"),
            ("char name[999999999]", "maximum object size"),
            ("char name[1000000]\nprint(name.len())", "stack limit"),
            ("int a[3] = [1,2]", "requires 3 elements"),
            ("int a[1] = [1]\nint b[2] = a", "requires 2 elements"),
            ('char id[2] = "abc"', "more than 2 code units"),
            ('str[3] text = "abcd"', "more than 3 code units"),
            ('growable(str)[3] text = "hi"', "fixed string cannot grow"),
            ('str[4] text = "x"\ntext += "y"', "cannot change size"),
            ("str names[2]", "explicit initializer"),
        ]:
            with self.subTest(code=code):
                self.reject(code, message)
        for operation in ["append(4)", "insert(0, 9)", "clear()", "pop()", "remove(0)", "extend([4])"]:
            with self.subTest(operation=operation):
                self.reject("int xs[3] = [1,2,3]\nxs." + operation, "cannot change size")


class FixedParameters(CompilerCase):
    def test_lengths_specialize_only_explicit_size_generics(self):
        self.output("""
generic N
fill(str[N] s) { return (N, s.len(), sizeof s) }
show(str s) { return (s.len(), sizeof s) }
str[16] a = "Hi"
str[8] b = "abcd"
print(fill(a), fill(b), fill("Hi"), fill("yo"), show(a), show(b))
""", "(16, 2, 32) (8, 4, 24) (2, 2, 16) (2, 2, 16) (2, 32) (4, 32)\n")
        lower = self.command("lower").stdout
        self.assertEqual(lower.count(b" fill(str["), 3)
        self.assertEqual(lower.count(b" show(str s)"), 1)

    def test_shared_element_and_dimension_bindings(self):
        self.output("""
generic T, N
pair(T a[N], T b[N]) { return (a[N - 1], b[0], N, sizeof a) }
print(pair([1,2], [3,4]), pair(["a", "b", "c"], ["d", "e", "f"]))
""", "(2, 3, 2, 8) (c, d, 3, 96)\n")

    def test_generic_default_and_dependent_count(self):
        self.output("""
generic N
pad(str[N] text, n = N) { char bytes[N + 1] = text; return (bytes, n) }
print(pad("xyz"))
""", "([120, 121, 122, 0], 3)\n")

    def test_direct_literals_use_stack_and_prove_last_index(self):
        self.output("""
generic N
last(int xs[N]) { return xs[N - 1] }
exercise() heap(0, static) { return last([3,4]) + last([5,6,7]) }
print(exercise())
""", "11\n")
        facts = self.command("lower").stdout
        self.assertIn(b"last(int xs[2])", facts)
        self.assertIn(b"last(int xs[3])", facts)
        self.assertEqual(facts.count(b"indexed load  proved OutOfBounds"), 2)

    def test_concrete_bounds_checked_for_dynamic_arguments(self):
        self.output("""
take(int xs[3]) { return xs[2] }
show(str[4] text) { return text.len() }
list(int) xs = [1,2,3]
str[10] name = "ok"
print(take(xs), show(name), show("abc"))
""", "3 2 3\n")
        self.fails("take(int xs[3]) {return xs[2]}\nlist(int) xs = [1,2]\nprint(take(xs))", "OutOfBounds")
        self.fails('show(str[4] text) {return text.len()}\nstr[10] s = "abcde"\nprint(show(s))', "OutOfBounds")

    def test_parameter_mutation_is_local_and_stack_backed(self):
        self.output("""
generic N
edit(int xs[N]) heap(0, static) { xs[1] = 7; return xs[1] }
change(copy int xs[3]) heap(0, static) { xs[0] = 11; return xs[0] }
work() heap(0, static) {
    int xs[3] = [1,2,3]
    return (edit(xs), change(xs), xs[0], xs[1])
}
print(work())
""", "(7, 11, 1, 2)\n")

    def test_size_constraints_fail_closed(self):
        for code, message in [
            ("generic N\nf(int a[N], int b[N]) {return N}\nprint(f([1],[1,2]))", "same size"),
            ("generic N\nf(int a[N]) {return N}\na=[1,2]\nprint(f(a))", "fixed array or string"),
            ("generic N\nf(N a, int b[N]) {return a}", "type cannot also be a size"),
            ("generic N\nf(N xs[N]) {return 1}", "size cannot also be a type"),
            ("generic N\nN f(str[N] text) {return N}\nprint(f(\"abc\"))", "size cannot be used as a result type"),
            ("generic N\nf(int a[N]) {a.append(1)}\nf([1])", "cannot change size"),
            ('show(str[2] x) {return x}\nprint(show("abc"))', "at most 2 code units"),
            ("f(int a[3]){return a[0]}\nint a[2] = [1,2]\nprint(f(a))", "requires 3 elements"),
        ]:
            with self.subTest(code=code):
                self.reject(code, message)

    def test_warm_incremental_and_fresh_instances_agree(self):
        for size in [2, 3, 8, 3]:
            source = f"""
generic N
size(str[N] value) {{ return N }}
str[{size}] message = "ok"
print(size(message), size("same"))
"""
            self.output(source, f"{size} 4\n")
            warm = self.command("lower").stdout
            self.assertEqual(warm, self.command("lower", "--no-cache").stdout)
            self.assertIn(f"size(str[{size}] value)".encode(), warm)


class FixedIncremental(CompilerCase):
    def compare(self, source, expected, checks):
        self.source(source)
        stats = self.command("build", "--timings", "-j4").stderr
        self.assertIn(f"checked {checks}   ".encode(), stats)
        self.command("build", "--no-cache", "-j1", "-o", "uncached")
        binary = self.work / "main"
        self.assertEqual(binary.read_bytes(), (self.work / "uncached").read_bytes())
        self.assertEqual(subprocess.check_output([binary], timeout=5), expected)

    def test_reuses_inline_promoted_and_parameter_storage(self):
        cases = [
            ("""
pack(int x) {
    int xs[3] = [x, x + 1, x + 2]
    char pad[129]
    str[16] text = "hello"
    xs[1] += x
    return xs.sum() + pad[128] + text.len()
}
main() { print(pack(3), pack(9)) }
""", b"20 44\n"),
            ("""
change(int xs[3]) { xs[0] += 1; return xs[0] }
main() { int x[3] = [2, 3, 4]; print(change(x), x) }
""", b"3 [2, 3, 4]\n"),
            ("""
make(int x) { int xs[3] = [x, x + 1, x + 2]; return xs }
main() { print(make(7), make(12)) }
""", b"[7, 8, 9] [12, 13, 14]\n"),
            ("""
work() { int x[2] = [4,9]; int y[2] = x[:]; str[7] msg = "ok"; char name[8]="hi"; print(x, y, msg, name[0]) }
main() { work() }
""", b"[4, 9] [4, 9] ok 104\n"),
        ]
        for source, expected in cases:
            with self.subTest(source=source):
                self.compare(source, expected, 0)
                self.compare(source.replace("main()", "main( )"), expected, 2)

    def test_size_instances_are_cached_by_dimension(self):
        source = """
generic N
size(str[N] s) { return N }
generic T, N
first(T xs[N]) { return xs[0] + N }
main() {
  int xs[2] = [1, 2]
  int ys[3] = [3, 4, 5]
  str[7] s = "a"
  print(size("ab"), size(s), first(xs), first(ys))
}
"""
        self.compare(source, b"2 7 3 6\n", 0)
        self.compare(source.replace("main()", "main( )"), b"2 7 3 6\n", 4)
        wider = source.replace("str[7]", "str[12]").replace("ys[3] = [3, 4, 5]", "ys[4] = [3, 4, 5, 6]")
        self.compare(wider, b"2 12 3 7\n", 2)
        self.compare(wider.replace("first(xs), first(ys)", "first(ys), first(xs)"), b"2 12 7 3\n", 4)

    def test_changed_aliasing_in_transitive_call_invalidates_stack_proof(self):
        source = """
leaf(list(int) xs) { return copy(xs) }
middle(list(int) xs) { return leaf(xs) }
top(int x) { int xs[3] = [x, x+1, x+2]; return middle(xs) }
main() { print(top(4), top(9)) }
"""
        copy = b"[4, 5, 6] [9, 10, 11]\n"
        tail = b"[5, 6] [10, 11]\n"
        self.compare(source, copy, 0)
        self.compare(source.replace("main()", "main( )"), copy, 4)
        view = source.replace("copy(xs)", "xs[1:]")
        self.compare(view, tail, 2)
        self.compare(view.replace("main()", "main( )"), tail, 4)
        self.compare(source.replace("main()", "main(  )"), copy, 2)

    def test_changed_numeric_call_does_not_invalidate_unrelated_stack_proof(self):
        source = """
plus(int n) { return n + 1 }
work(int x) { int xs[2] = [x, plus(x)]; return xs.sum() }
main() { print(work(8)) }
"""
        self.compare(source, b"17\n", 0)
        self.compare(source.replace("n + 1", "n + 2"), b"18\n", 2)


class FixedOwnership(CompilerCase):
    def test_escaping_view_and_recursive_aliases_survive_caller_reuse(self):
        self.output("""
tail(list(int) xs) { return xs[:][1:] }
make(int n) { int xs[3] = [n, n+1, n+2]; return tail(xs) }
print(make(1), make(8), make(33))
""", '[2, 3] [9, 10] [34, 35]\n')
        self.assertIn(b"escaping heap storage", self.command("lower").stdout)

    def test_promoted_result_obeys_allocator_and_error_tag(self):
        self.fails("""
make() { char bytes[16]; return bytes }
work() heap(0) { return make() }
print(work())
""", "OutOfMemory", "err")

    def test_text_aliasing_operations_retain_result_owner(self):
        self.output("""
repeat(int n) { str[8] text = "hello"; return text * n }
strip_text() { str[8] text = " hello "; return copy(text.strip()) }
parts() { str[16] text = "a,b,c"; return [copy(p) for p in text.split(",")] }
print(repeat(1), repeat(2), repeat(1), strip_text(), strip_text(), parts(), parts())
""", "hello hellohello hello hello hello [a, b, c] [a, b, c]\n")
        self.fails('fail() {str[8] msg = "bad"; panic(msg)}\nfail()', "bad")

    def test_workers_consume_materialized_fixed_storage(self):
        self.output("""
generic N
worker(int xs[N]) { return xs[N-1] }
reverse(list(int) xs) { return xs[:] }
fork_worker(int n) { int xs[3] = [n, n+1, n+2]; return thread.start(reverse, xs) }
a = fork_worker(11)
b = fork_worker(17)
c = thread.start(worker, [1,2,3])
print(join(a), join(b), join(c))
""", '[11, 12, 13] [17, 18, 19] 3\n')

    def test_zero_argument_frame_reuse_and_nested_field_view(self):
        self.output("""
dataclass R { char bytes[4]; str text; int z }
dataclass P { R value; str[5] name; double d }
make() {
    soa P xs[2] = [P(R("hi", "aaa", 1), "a", 1.5), P(R("xx", "bbb", 2), "b", 2.5)]
    return xs[0].value.bytes[:]
}
for i in 1..128 { assert make()[1] == 105 }
print(make(), make())
""", "[104, 105, 0, 0] [104, 105, 0, 0]\n")

    def test_stack_rows_and_projected_fields_survive_thread_publication(self):
        self.output("""
dataclass R { int xs[3]; str[5] id; int z }
worker(int xs[3]) { return xs[:] }
rows(list(R) values) { return values[0].xs }
fork_worker() {
    soa R xs[2] = [R([1,2,3], "a", 8), R([3,4,5], "b", 11)]
    return thread.start(worker, xs[1].xs)
}
batch() {
    aosoa(4) R xs[2] = [R([1,2,3], "a", 8), R([3,4,5], "b", 11)]
    return thread.start(rows, xs)
}
a = fork_worker()
b = batch()
print(join(a), join(b))
""", '[3, 4, 5] [1, 2, 3]\n')

    def test_fixed_field_from_variadic_pack_escapes(self):
        self.output("""
dataclass R { int values[3]; str[5] id }
take(R... xs) { return xs[0].values }
print(take(R([1,2,3], "a")), take(R([4,5,6], "b")))
""", "[1, 2, 3] [4, 5, 6]\n")


class FixedFields(CompilerCase):
    def test_record_layout_inline_and_assignment(self):
        self.output("""
dataclass R { char id[4]; int seq; str[8] name }
r = R("ab", 7, "xyz")
print(sizeof r, alignof r, sizeof r.id, alignof r.id, sizeof r.name)
r.id[2] = 99
r.name = "abc"
print(r)
""", "32 8 4 1 24\nR(id=[97, 98, 99, 0], seq=7, name=abc)\n")
        report = self.command("layout").stdout
        self.assertIn(b"uint8[4]   offset 0   size 4", report)
        self.assertIn(b"str[8]   offset 8   size 24", report)

    def test_tuple_updates_preserve_fixed_shapes(self):
        self.output("""
dataclass R { int xs[3]; str[5] id; int z }
r = R([1,2,3], "a", 8)
r.xs, r.id = ([4,5,6], "hello")
print(r)
""", "R(xs=[4, 5, 6], id=hello, z=8)\n")

    def test_row_layouts_preserve_fields_through_reorder_and_removal(self):
        for layout in ["aos", "soa", "aosoa(4)", "aosoa(line)"]:
            with self.subTest(layout=layout):
                self.output(f"""
dataclass R {{ int xs[3]; str[5] id; int z }}
{layout} xs = [R([1,2,3], "a", 8), R([3,4,5], "b", 11)]
xs[0].xs[2] += 6
xs[1].id = "abcd"
x = xs.remove(0)
xs.reverse()
print(x, xs, sizeof x.xs, sizeof xs[0].id)
""", "R(xs=[1, 2, 9], id=a, z=8) [R(xs=[3, 4, 5], id=abcd, z=11)] 12 16\n")

    def test_stack_only_projected_mutation_and_reads(self):
        for layout in ["aos", "soa", "aosoa(8)"]:
            with self.subTest(layout=layout):
                self.output(f"""
dataclass R {{ int xs[3]; str[5] id; int z }}
work() heap(0, static) {{
    {layout} R xs[2] = [R([1,2,3], "a", 8), R([3,4,5], "b", 11)]
    xs[0].xs[1] = 7
    return xs[0].xs[1] + xs[1].z
}}
print(work())
""", "18\n")
                self.assertEqual(self.command("run", "--check-principal", "work").stdout, b"18\n")
                lower = self.command("lower").stdout
                self.assertNotIn(b"escaping heap storage", lower)
                self.assertIn(b"indexed load  proved OutOfBounds", lower)

    def test_mixed_nested_managed_field_removal(self):
        self.output("""
dataclass R { char bytes[4]; str text; int z }
dataclass P { R value; str[5] name; double d }
aosoa(8) xs = [P(R("hi","aaa",1),"a",1.5), P(R("xx","bbb",2),"b",2.5)]
x = xs.pop()
print(x.value.bytes, x.value.text, x.name, xs[0].value.bytes, xs[0].name)
""", "[120, 120, 0, 0] bbb b [104, 105, 0, 0] a\n")

    def test_shape_mismatches_before_row_mutation(self):
        prefix = 'dataclass R {int xs[3]; str[5] id}\nr = R([1,2,3],"a")\n'
        for expression, reason in [
            ("r.xs = [4]", "requires 3 elements"),
            ("r.xs.append(2)", "cannot change size"),
            ('r.id = "abcdef"', "more than 5 code units"),
            ('xs = [r]\nxs[0].id = "abcdef"', "more than 5 code units"),
            ('xs = [r]\nxs[0].xs.clear()', "cannot change size"),
            ('xs = [r]\nxs[0].xs = [1,2]', "requires 3 elements"),
        ]:
            with self.subTest(expression=expression):
                self.reject(prefix + expression, reason)


class FixedRangeStorage(CompilerCase):
    def test_dynamic_small_fixed_range_copies_without_allocation(self):
        self.source("""
noinline read_range(int start,int stop,int n) heap(0, static) {
    int values[12]=[n,n+1,n+2,n+3,n+4,n+5,n+6,n+7,n+8,n+9,n+10,n+11]
    int saved[8]=values[start:stop]
    values[2]=99
    return saved.sum(),values[2]
}
print(read_range(2,10,1))
match read_range(2,9,1) { ok(v) => print(v) panic(e) => print(e) }
match read_range(2,11,1) { ok(v) => print(v) panic(e) => print(e) }
""")
        expected=b"(52, 99)\nOutOfBounds\nOutOfBounds\n"
        for target in ("v1","v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run","--target="+target).stdout,expected)
                lower=self.command("lower","--target="+target).stdout
                self.assertEqual(lower.count(b"descriptor-free frame"),2)
                self.assertIn(b"statically selected borrowed scalar snapshot",lower)
                listing=self.command("build","--asm","--no-cache","--target="+target).stdout
                self.assertNotIn(b"<rt_view_words>",listing)
                self.assertNotIn(b"<rt_array>",listing)
                self.assertNotIn(b"<rt_snapshot_unique_span>",listing)
                image=(self.work/"main").read_bytes()
                self.command("build","--target="+target)
                self.assertEqual((self.work/"main").read_bytes(),image)

    def test_native_fixed_scalar_list_interpolation_on_stack(self):
        self.source("""
noinline display(int n) heap(0, static) {
    bool flags[3]=[true,false,n>0]
    int8 small[3]=[-8,0,7]
    uint16 wide[2]=[513,65535]
    float fs[2]=[1.25,-2.5]
    double ds[2]=[3.75,4.5]
    print(f"{n}: {flags} {small} {wide} {fs} {ds}!")
}
display(3)
""")
        expected=b"3: [true, false, true] [-8, 0, 7] [513, 65535] [1.25, -2.5] [3.75, 4.5]!\n"
        for target in ("v1","v3"):
            with self.subTest(target=target):
                flags=("--target="+target,)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                lower=self.command("lower",*flags).stdout
                self.assertEqual(lower.count(b"descriptor-free frame"),5)
                self.assertIn(b"interpolate using native packet and fixed stack buffer",lower)
                listing=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_format_native_list_fixed>",listing)
                self.assertNotIn(b"<rt_format_fixed>",listing)
                self.assertNotIn(b"<rt_array>",listing)
                self.assertNotIn(b"<rt_move>",listing)
                self.assertNotIn(b"<rt_drop>",listing)
                image=(self.work/"main").read_bytes()
                self.command("build",*flags)
                self.assertEqual((self.work/"main").read_bytes(),image)
