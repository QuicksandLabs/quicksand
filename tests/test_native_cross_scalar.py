import random

import test_native
import test_native_integer
import test_native_intrinsics
import test_units
from test_native_cross import CrossCase, TARGETS


class CrossInteger(CrossCase):
    variants = CrossCase.output
    test_integer_conversions = test_native.Native.test_integer_conversions
    test_inclusive_endpoints = test_native.Native.test_inclusive_endpoints
    test_register_affinity_and_exceptions = test_native.Native.test_register_affinity_and_exceptions
    test_register_pressure = test_native.Native.test_register_pressure
    test_immediate_encodings = test_native.Native.test_immediate_encodings
    test_arithmetic_modes = test_native_integer.IntegerHelpers.test_arithmetic_modes
    test_bit_count_and_high_product = test_native_intrinsics.Intrinsics.test_bit_count_and_high_product
    test_wrapped_and_constant_operands = test_native_intrinsics.Intrinsics.test_wrapped_and_constant_operands
    test_integer_roots_near_squares = test_native_integer.IntegerHelpers.test_integer_roots_near_squares
    test_gcd_absolute_value_and_powers = test_native_integer.IntegerHelpers.test_gcd_absolute_value_and_powers
    test_domains_and_wrap = test_native_integer.IntegerHelpers.test_domains_and_wrap
    test_dynamic_floor_and_nearest_ties_to_even = test_units.Units.test_dynamic_floor_and_nearest_ties_to_even
    test_wide_exact_rational_rounding_against_python = test_units.Units.test_wide_exact_rational_rounding_against_python

    def test_fixed_scalar_array_payloads_and_dynamic_indices(self):
        self.source("""
noinline indexed(int n,int x) {
    int a[3]=[1,x,3]
    a[n] += 2
    return a[n]+a.len()
}
noinline copy_local(int n,int x) {
    int8 a[5]=[-1,2,-3,4,5]
    int8 b[5]=a
    b[n]=(int8)x
    return (int)a[n]*100 + (int)b[n]
}
noinline zero(int n) {
    uint16 a[65]=0
    a[n]=513
    return (int)a[n]+(int)a[0]+a.len()
}
noinline real(int n,double x) {
    double a[3]=[1.25,x,3.5]
    a[n] += 2.0
    return a[n]+a[0]
}
print(indexed(1,4),indexed(2,4),copy_local(2,7),zero(64),real(1,4.5))
match indexed(3,4) { ok(v) => print(v) panic(e) => print(e) }
match indexed(-1,4) { ok(v) => print(v) panic(e) => print(e) }
""")
        expected = b"9 8 -293 578 7.75\nOutOfBounds\nOutOfBounds\n"
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target, "--asm", "--no-cache", "-j1")
                self.assertEqual(self.build(target, "-j4")[0], image)
                self.expect(target, expected)
                stack = self.command("stack", "--target=" + target).stdout
                self.assertIn(b"zero: frame 144 bytes", stack)
                lower = self.command("lower", "--target=" + target).stdout
                self.assertIn(b"130-byte direct fixed-array stack payload, no descriptor", lower)

    def test_small_fixed_scalar_ranges_copy_across_targets(self):
        self.source("""
noinline work(int n) {
    int8 values[5]=[-1,2,-3,4,5]
    int8 tail[3]=values[2:]
    int8 end[2]=values[-2:]
    values[2]=(int8)n
    return (int)tail[0]*100+(int)values[2]+(int)end[-1]
}
print(work(7))
""")
        expected=b"-288\n"
        self.assertEqual(self.command("run").stdout,expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image,_=self.build(target,"--asm","--no-cache","-j1")
                self.assertEqual(self.build(target,"-j4")[0],image)
                self.expect(target,expected)

    def test_fixed_scalar_reverse_across_targets(self):
        self.source("""
noinline calc(int n) {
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
    print(a[0],a[4],a[-1],b[0],b[-1],c[0],c[-1],d[0],d[-1],one[0])
}
calc(3)
""")
        expected=b"11 7 3 10 1 5 1 3.75 1.25 3\n"
        self.assertEqual(self.command("run").stdout,expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image,_=self.build(target,"--asm","--no-cache","-j1")
                self.assertEqual(self.build(target,"-j4")[0],image)
                self.expect(target,expected)
                self.assertEqual(self.command("lower","--target="+target).stdout.count(
                                 b"direct fixed-array scalar reverse, no owner header or allocation"),5)
        # A mutation cannot silently change a previously formed snapshot.
        # The native RISC slice subset still rejects required independent
        # snapshots until it supports their owning allocation.
        self.source("""
work() {
    int a[4]=[1,2,3,4]
    saved=a[:]
    a.reverse()
    print(saved[0],a[0])
}
work()
""")
        self.assertEqual(self.command("run").stdout,b"1 4\n")
        for target in TARGETS:
            self.assertIn(b"a scalar slice requiring an independent snapshot",
                          self.command("build","--target="+target,status=1).stderr)

    def test_fixed_scalar_array_iteration_and_checked_reductions(self):
        self.source("""
noinline measure(int n,int x) {
    int8 a[5]=[-1,2,-3,4,5]
    a[n]=(int8)x
    total=0
    for v in a { total += (int)v }
    return total + (int)sum(a) + (int)(a.min() ?? 0) + (int)(a.max() ?? 0)
}
noinline overflow(int64 x) {
    int64 a[2]=[x,1]
    return sum(a)
}
noinline overflow8(int8 x) {
    int8 a[2]=[x,10]
    return sum(a)
}
noinline zero_large(int n) {
    int a[4097]=0
    a[n]=7
    return a[n]+a[0]+a.len()
}
print(measure(2,7),measure(3,-4),zero_large(4096))
match overflow(9223372036854775807) { ok(v) => print(v) panic(e) => print(e) }
match overflow8(120) { ok(v) => print(v) panic(e) => print(e) }
""")
        expected = b"40 -1 4104\nIntegerOverflow\nIntegerOverflow\n"
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target, "--asm", "--no-cache")
                self.assertEqual(self.build(target)[0], image)
                self.expect(target, expected)

    def test_borrowed_contiguous_scalar_array_spans(self):
        self.source("""
noinline measure(int n,int end) {
    int16 a[5]=[-3,4,-5,6,7]
    view=a[n:end]
    inner=view[:2]
    total=0
    for v in view { total += (int)v }
    return total + (int)sum(inner) + view.len()
}
print(measure(1,4),measure(0,5),measure(4,2),measure(5,99))
match measure(-1,4) {ok(v)=>print(v) panic(e)=>print(e)}
noinline get(int n,int index) {
    int8 a[5]=[-1,2,-3,4,5]
    view=a[n:]
    return (int)view[index]+(int)view[-1]
}
noinline bounds(int n,int stop) {
    int8 a[5]=[-1,2,-3,4,5]
    view=a[n:stop]
    return (int)(view.min() ?? 0)+(int)(view.max() ?? 0)
}
noinline after(int n) {
    int16 a[5]=[-3,4,-5,6,7]
    view=a[1:]
    v=view[0]
    a[n]=9
    return (int)v+(int)a[n]
}
print(get(1,1),bounds(1,4),bounds(4,3),after(1))
match get(1,5) {ok(v)=>print(v) panic(e)=>print(e)}
noinline readbig(int a[6],int n) {
    s=a[n:-1]
    return sum(s)+s.len()
}
noinline readsmall(int16 a[4],int n) {
    s=a[-3:n]
    return (int)sum(s)+s.len()
}
noinline maincalc(int n) {
    int a[6]=[1,2,3,4,5,6]
    int16 b[4]=[1,2,3,4]
    return readbig(a,n)+readsmall(b,n)
}
noinline limits(int n) {
    uint64 a[3]=[2,3,4]
    s=a[-20:20]
    t=s[n:40]
    return sum(t)
}
print(maincalc(2),limits(0),limits(2),limits(99))
noinline real_span(int n,double a) {
    double b[4]=[1.0,a,3.0,4.0]
    s=b[n:]
    return s[0]+s[-1]
}
noinline branch(bool b,int n) {
    int a[5]=[1,2,3,4,5]
    s=a[1:]
    if b { return sum(s) }
    return s[n]
}
print(real_span(1,2.5),branch(true,0),branch(false,2))
""")
        expected = b"7 15 0 0\nOutOfBounds\n2 1 0 13\nOutOfBounds\n18 9 4 0\n6.5 14 4\n"
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target, "--no-cache", "-j1")
                self.assertEqual(self.build(target, "-j4")[0], image)
                self.expect(target, expected)
                lower = self.command("lower", "--target=" + target).stdout
                self.assertIn(b"16-byte borrowed contiguous scalar slice", lower)

    def test_borrowed_scalar_span_reverse_iteration(self):
        self.source("""
noinline reverse(int n) {
    int16 a[5]=[1,2,3,4,5]
    s=a[n:]
    int result=0
    for x in s.reverse_iter() { result=result*10+(int)x }
    return result
}
noinline pulls(int n) {
    int16 a[4]=[-1,2,3,4]
    v=a[n:]
    it=v.reverse_iter()
    x=(int)(it.next() ?? -9)
    y=(int)(it.next() ?? -9)
    z=(int)(it.next() ?? -9)
    return x*100+y*10+z
}
noinline sumrev(int n) {
    int a[5]=[1,2,3,4,5]
    return sum(a[n:].reverse_iter())
}
print(reverse(0),reverse(2),reverse(5))
print(pulls(1),pulls(3),pulls(4),sumrev(2),sumrev(5))
""")
        expected=b"54321 543 0\n432 301 -999 12 0\n"
        self.assertEqual(self.command("run").stdout,expected)
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target,"--no-cache")
                self.expect(target,expected)
                lower=self.command("lower","--target="+target).stdout
                self.assertIn(b"16-byte borrowed contiguous scalar slice",lower)

    def test_scalar_slice_snapshot_requires_independent_storage(self):
        self.source("""
noinline snapshot(int n) {
    int a[3]=[1,2,3]
    v=a[:]
    a[n]=9
    return v[0]
}
print(snapshot(0))
""")
        self.assertEqual(self.command("run").stdout, b"1\n")
        for target in TARGETS:
            with self.subTest(target=target):
                error = self.command("build", "--target=" + target, status=1).stderr
                self.assertIn(b"scalar slice requiring an independent snapshot", error)

    def test_large_fixed_array_readonly_argument_abi(self):
        self.source("""
noinline sum5(int a[5],int n) { return a[n]+sum(a) }
noinline relay(int a[5],int n) { return sum5(a,n) }
noinline calc(int n) { int a[5]=[n,2,3,4,5]; return relay(a,1)+a[0] }
generic N
noinline measure(int xs[N],int n) { return xs[n] + N }
noinline lots(int a,int b,int c,int d,int e,int f,int g,int h,int xs[5]) {
    return a+b+c+d+e+f+g+h+xs[4]
}
noinline more(int n) {
    int a[5]=[n,2,3,4,5]
    return lots(1,2,3,4,5,6,7,8,a)+measure(a,2)+a[0]
}
noinline bounds(int n) { int a[5]=[9,2,3,4,5]; return relay(a,n) }
print(calc(7))
print(more(7))
match calc(2147483647) { ok(v) => print(v) panic(e) => print(e) }
match bounds(5) { ok(v) => print(v) panic(e) => print(e) }
""")
        expected = b"30\n56\nIntegerOverflow\nOutOfBounds\n"
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, listing = self.build(target, "--asm", "--no-cache")
                self.assertEqual(self.build(target)[0], image)
                self.expect(target, expected)
                stack = self.command("stack", "--target=" + target).stdout
                self.assertIn(b"sum5: frame 0 bytes", stack)
                self.assertIn(b"relay: frame 32 bytes", stack)
                self.assertIn(b"calc: frame 64 bytes", stack)
                lower = self.command("lower", "--target=" + target).stdout
                self.assertIn(b"one-word fixed-array argument, static extent", lower)
                relay = listing.split(b"\nrelay:\n", 1)[1].split(b"\nsum5:\n", 1)[0]
                self.assertNotIn(b" ldr w" if target == "aarch64" else b" lwu ", relay)

    def test_small_fixed_array_by_value_abi(self):
        self.source("""
noinline change(int a[4],int n,int value) { a[n]=value; return sum(a) }
noinline work(int n) {
    int a[4]=[n,n+2,n+4,n+8]
    return change(a,1,99)+a[1]
}
noinline edge(int a,int b,int c,int d,int e,int f,int g,int x[4],int tail) {
    return a+2*b+3*c+4*d+5*e+6*f+7*g + x[0]+2*x[1]+4*x[2]+8*x[3]+16*tail
}
noinline relay(int x[4],int n) { return edge(1,2,3,4,5,6,7,x,n) }
noinline sample(int n) {
    int a[4]=[n,n+2,n+4,n+8]
    return relay(a,11)+a[3]
}
noinline tiny(int8 x[7]) { return (int)x[0]+10*(int)x[2]+100*(int)x[6] }
noinline partial(uint16 x[7]) { return (int)x[0]+(int)x[4]+(int)x[6] }
noinline real(double x[2],int n) { return x[n] }
noinline bits(int n,double x) {
    int8 a[7]=[-3,5,(int8)n,7,8,9,-2]
    uint16 b[7]=[1024,2,3,4,513,6,65500]
    double c[2]=[x,9.5]
    print(tiny(a),partial(b),real(c,0),real(c,1))
}
print(work(7))
print(sample(7))
bits(9,-0.0)
""")
        expected = b"141\n520\n-113 67037 -0.0 9.5\n"
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, listing = self.build(target, "--asm", "--no-cache")
                self.assertEqual(self.build(target)[0], image)
                self.expect(target, expected)
                lower = self.command("lower", "--target=" + target).stdout
                self.assertIn(b"one-word by-value fixed-array argument", lower)
                self.assertIn(b"two-word by-value fixed-array argument", lower)
                relay = listing.split(b"\nrelay:\n", 1)[1].split(b"\nedge:\n", 1)[0]
                # After seven integer arguments, Arm uses two stack words
                # for this aggregate, while the RV64 call splits reg/stack.
                # The independent trailing argument occupies the next word.
                if target == "aarch64":
                    self.assertIn(b"str x10, [sp, #0]", relay)
                    self.assertIn(b"str x10, [sp, #8]", relay)
                    self.assertRegex(relay, rb"str x[0-9]+, \[sp, #16\]")
                else:
                    self.assertIn(b"addi a7, t1, 0", relay)
                    self.assertIn(b"sd t1, 0(sp)", relay)
                    self.assertRegex(relay, rb"sd s[0-9]+, 8\(sp\)")

    def test_quantity_abi_and_shared_product_kernel(self):
        self.output("""
int64(ms) panic relay(int64(ms) wait) { return wait + 1ms }
check(int64(ms) wait, uint64 base) {
    x = relay(wait)
    print(x, x.to(s, floor), x.to(s, round))
    print(pow_mod(base, 2, 18446744073709551615))
}
check(1499ms, 18446744073709551614)
check(-2501ms, 11)
""", "1500ms 1s 2s\n1\n-2500ms -3s -2s\n121\n")

    def test_constant_absence_has_no_success_path(self):
        source = """
inline absent(int n) { return ilog2(0) ?? n }
for i in 1..4 {
    print(absent(i), isqrt(-1) ?? i, "abc".index("z") ?? i)
}
match checked_mul(2147483647, 2) {
    ok(x) => print(x)
    none => print("absent")
}
"""
        expected = b"1 1 1\n2 2 2\n3 3 3\n4 4 4\nabsent\n"
        self.source(source)
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target, "--no-cache")
                self.command("check", "--target=" + target)
                self.assertEqual(self.build(target, "--asm")[0], image)
                self.expect(target, expected)

    def test_integer_helpers_preserve_source_order(self):
        self.output("""
mark(int x) { print(x); return x }
print(pow_mod(mark(2), mark(5), mark(7)))
print(checked_add(mark(8), mark(9)))
""", "2\n5\n7\n4\n8\n9\n17\n")
        for source, message in [
            ("x = 2147483647\nprint(checked_add(x, 1))", b"none at line 2\n"),
            ("x = -2147483648\nprint(abs(x))", b"panic at line 2: IntegerOverflow\n"),
            ("n = 0\nprint(pow_mod(-5, 3, n))", b"panic at line 2: DivisionByZero\n"),
        ]:
            self.source(source)
            for target in TARGETS:
                with self.subTest(target=target, source=source):
                    self.build(target)
                    self.expect(target, b"", 1, message)

    def test_checked_divisions_shifts_and_comparisons(self):
        rng = random.Random(4739)
        for width in [8, 16, 32, 64]:
            for signed in [True, False]:
                ty = f"{'' if signed else 'u'}int{width}"
                low = -(1 << (width - 1)) if signed else 0
                high = low + (1 << width) - 1
                edges = [low, high, width, width - 1, 0, 1, 2, high - 1]
                if signed:
                    edges.extend([-2, -1, low + 1])
                cases = [(x, y) for x in edges for y in edges]
                cases.extend((rng.randint(low, high), rng.randint(0, width + 4)) for _ in range(18))
                code = [f"check({ty} x, {ty} y) {{"]
                for op in ("floordiv(x,y)", "x % y", "x << y", "x >> y", "-x", "x * y", "x + y", "x - y"):
                    code.append(f"match {op} {{ ok(v) => print(v) panic(e) => print(e) }}")
                code.append("print(x == y, x != y, x > y, x >= y, x < y, x <= y, ~x, mulhi(x,y))")
                code.append("}")
                code.append(f"wraps(wrap {ty} x, wrap {ty} y) {{ print(x << y, x >> y, -x, x*y) }}")
                expected = []

                def normalized(x):
                    return (x - low) % (1 << width) + low

                for a, b in cases:
                    code += [f"check({a}, {b})", f"wraps({a}, {b})"]
                    divide = [a // b, a % b] if b else ["DivisionByZero"] * 2
                    shifts = [a << b, a >> b] if 0 <= b < width else ["InvalidShift"] * 2
                    for n in [*divide, *shifts, -a, a * b, a + b, a - b]:
                        expected.append(str(n) if isinstance(n, str) or low <= n <= high else "IntegerOverflow")
                    relations = [a == b, a != b, a > b, a >= b, a < b, a <= b]
                    expected.append(" ".join(map(str, [*relations, normalized(~a), a * b >> width])).lower())
                    sh = b & (width - 1)
                    expected.append(" ".join(str(normalized(n)) for n in [a << sh, a >> sh, -a, a * b]))
                with self.subTest(kind=ty):
                    self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_eight_register_boundary_and_stack_arguments(self):
        for position in [0, 5, 6, 7, 8, 17]:
            args = [f"int64 a{i}" for i in range(23)]
            values = [str((1 << 48) + i) for i in range(len(args))]
            args.insert(position, "str text")
            values.insert(position, '"hello"')
            source = f"noinline check({', '.join(args)}) {{\n"
            source += "print(" + ", ".join(a.split(" ")[1] for a in args) + ")\n"
            source += "return text\n}\n"
            source += f"print(check({', '.join(values)}))\n"
            with self.subTest(at=position):
                self.output(source, " ".join(values).replace('"', '') + "\nhello\n")

    def test_no_calls_in_text_kernel(self):
        self.source(r'''
int lines(str text) { return text.count("\n") }
int scan(str text) {
    n = 0
    for c in text { if c == '\n' { n += 1 } }
    return n
}
print(lines("\n\n\n"), lines(""), scan("abc"), scan("a\nb\nc"))
''')
        for target in TARGETS:
            with self.subTest(target=target):
                image, assembly = self.build(target, "--asm")
                stack = self.command("stack", "--target=" + target).stdout
                self.assertIn(b"lines: frame 0 bytes, peak 0 bytes", stack)
                for name in ["lines", "scan"]:
                    code = assembly.decode().split("\n" + name + ":\n", 1)[1].split("  ret\n", 1)[0]
                    self.assertNotRegex(code, r"\b(call|bl|jal|jalr|sp)\b")
                    self.assertRegex(code, r"\b(ldrb|lbu)\b")
                self.assertLess(len(image), 4096)
                self.expect(target, b"3 0 0 2\n")

    def test_count_across_vector_and_page_boundaries(self):
        rng = random.Random(4041)
        code = ['count(str s) { print(s.count("a"), s.count("\\0")) }']
        expected = []
        for size in [*range(66), 127, 128, 129, 4095, 4096, 4097, 65535, 65536, 65537, 262144]:
            text = ''.join(rng.choices("abbc\0a", k=size)) if size != 262144 else "a" * size
            code.append('count("' + text.replace("\0", "\\0") + '")')
            expected.append(f"{text.count('a')} {text.count(chr(0))}\n")
        self.source("\n".join(code))
        for target in TARGETS:
            with self.subTest(target=target):
                image, listing = self.build(target, "--asm")
                self.assertEqual(image, self.build(target, "--no-cache")[0])
                for instruction in (b"cmeq ", b"saddlp ", b"sadalp ", b"addv "):
                    self.assertEqual(instruction in listing, target == "aarch64")
                self.assertNotIn(b"rt_count", listing)
                self.expect(target, "".join(expected).encode())
        self.source('count(str s) { return s.count("a") }\nprint(count("aaa"))')
        self.assertNotIn(b"cmeq ", self.build("aarch64", "--asm")[1])
        self.expect("aarch64", b"3\n")

    def test_handler_payloads_and_restoration(self):
        self.output(r'''
choose(int i, str text) {
    if i == 0 { return none }
    if i == 1 { return err(text) }
    if i == 2 { panic(text) }
    return i * i
}
visit(int i, str text) {
    match choose(i,text) {
        ok(value) => print("ok",value)
        panic(e) => print("panic",e)
        err(e) => print("err",e)
        none => print("none")
    }
    print(checked_mul(i,i) ?? -1)
}
for i in 0..3 { visit(i,"message") }
visit(100000,"ignored")
''', "none\n0\nerr message\n1\npanic message\n4\nok 9\n9\npanic IntegerOverflow\n-1\n")

    def test_early_return_recursion_and_stack_exhaustion(self):
        self.source("""
int panic sum(int n) {
    if n == 0 { return 0 }
    return n + sum(n - 1)
}
print(sum(20))
match sum(200000) { ok(v) => print(v) panic(e) => print(e) }
print(sum(10))
""")
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target, "--asm")
                self.expect(target, b"210\nStackOverflow\n55\n")
                stack = self.command("stack", "--target=" + target).stdout
                self.assertRegex(stack, rb"sum: frame \d+ bytes, peak unknown, unknown call sum at line 4")

    def test_unhandled_error_after_catching_previous_failure(self):
        self.source('''
stop(str reason) { panic(reason) }
match stop("caught") { panic(e) => print(e) }
stop("uncaught")
''')
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target, "--asm")
                self.expect(target, b"caught\n", 1, b"panic at line 2: uncaught\n")

    def test_long_conditional_jump_relaxation(self):
        statements = "\n".join(f"x += {n}" for n in range(721))
        self.source(f"""
grow(bool skip, wrap int x) {{
    if !skip {{
        {statements}
    }}
    return x
}}
print(grow(true,3), grow(false,7))
""")
        for target in TARGETS:
            with self.subTest(target=target):
                image, listing = self.build(target, "--asm")
                self.assertEqual(image, self.build(target, "--no-cache")[0])
                if target == "riscv64":
                    self.assertRegex(listing, rb"b(?:eq|ne) .*\n[^\n]*  j 0x[0-9a-f]+")
                self.expect(target, f"3 {sum(range(721)) + 7}\n".encode())


class CrossFixedSpanCopy(CrossCase):
    def test_dynamic_fixed_range_copy_and_extent_check(self):
        self.source("""
noinline cut(int start,int end,int n) {
    int values[20]=[n,n+1,n+2,n+3,n+4,n+5,n+6,n+7,n+8,n+9,n+10,n+11,n+12,n+13,n+14,n+15,n+16,n+17,n+18,n+19]
    int saved[8]=values[start:end]
    values[start]=99
    return saved.sum(),values[start]
}
print(cut(3,11,10))
match cut(3,10,10) { ok(v) => print(v) panic(e) => print(e) }
match cut(17,25,10) { ok(v) => print(v) panic(e) => print(e) }
match cut(-1,7,10) { ok(v) => print(v) panic(e) => print(e) }
print(cut(0,8,10))
""")
        expected=b"(132, 99)\nOutOfBounds\nOutOfBounds\nOutOfBounds\n(108, 99)\n"
        self.assertEqual(self.command("run").stdout,expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image,_=self.build(target,"--asm","--no-cache","-j1")
                self.assertEqual(self.build(target,"-j4")[0],image)
                self.expect(target,expected)

    def test_nested_small_dynamic_fixed_range_copy(self):
        self.source("""
noinline cut(int start,int end,int n) {
    uint8 values[7]=[1,2,3,4,5,6,7]
    uint8 saved[3]=values[:][start:end]
    values[2]=(uint8)n
    return (int)saved[0]*100+(int)saved[1]*10+(int)saved[2],(int)values[2]
}
print(cut(2,5,99))
print(cut(4,7,42))
match cut(2,4,99) { ok(v) => print(v) panic(e) => print(e) }
""")
        expected=b"(345, 99)\n(567, 42)\nOutOfBounds\n"
        self.assertEqual(self.command("run").stdout,expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image,_=self.build(target,"--asm","--no-cache","-j1")
                self.assertEqual(self.build(target,"-j4")[0],image)
                self.expect(target,expected)
