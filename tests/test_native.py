import math
import operator
import random
import struct

from support import CompilerCase


class Native(CompilerCase):
    def test_native_header_list_copy_has_independent_owned_cells(self):
        self.source("""noinline visit(int n) {
    mut xs=[str(n),str(n+1)]
    let copied=copy(xs)
    xs[0]=str(n+900)
    let a=xs[0].len()
    let b=copied[0].len()
    let c=copied[1].len()
    return a+b+c
}
print(visit(9),visit(99))
""")
        self.assertEqual(self.command("run").stdout,b"6 8\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_clone_header_list>",asm)
        self.assertNotIn(b"<rt_clone>",asm)

    def test_integer_conversions(self):
        kinds = [(bits, signed) for bits in (8, 16, 32, 64) for signed in (True, False)]
        for width, source_signed in kinds:
            source = f"{'' if source_signed else 'u'}int{width}"
            low = -(1 << (width - 1)) if source_signed else 0
            high = low + (1 << width) - 1
            values = {low, low + 1, high, high - 1, 0, 1}
            for bits, signed in kinds:
                limit = 1 << (bits - int(signed))
                for value in [limit - 1, limit, limit + 1, -limit, -limit - 1, -1]:
                    if low <= value <= high:
                        values.add(value)
            code = [f"check({source} x) {{"]
            expected = []
            for bits, signed in kinds:
                ty = f"{'' if signed else 'u'}int{bits}"
                code.append(f"match ({ty}) x {{ ok(v) => print(v) panic(e) => print(e) }}")
                code.append(f"print((wrap {ty}) x)")
            code.append("}")
            for value in sorted(values):
                code.append(f"check({value})")
                for bits, signed in kinds:
                    start = -(1 << (bits - 1)) if signed else 0
                    reduced = (value - start) % (1 << bits) + start
                    expected.append(str(value) if value == reduced else "CastOutOfRange")
                    expected.append(str(reduced))
            with self.subTest(source=source):
                self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_double_to_integer(self):
        values = [-math.inf, math.inf, math.nan, 0.0, -0.0, -1.5, -0.5, 0.25, 1.5, 7e300]
        kinds = [(bits, signed) for bits in (8, 16, 32, 64) for signed in (True, False)]
        code = ["check(double x) {"]
        for bits, signed in kinds:
            ty = f"{'' if signed else 'u'}int{bits}"
            edge = float(1 << (bits - int(signed)))
            for boundary in [edge, -edge]:
                values.extend([boundary, math.nextafter(boundary, math.inf), math.nextafter(boundary, -math.inf)])
            for target in [ty, f"wrap {ty}"]:
                code.append(f"match ({target}) x {{ ok(v) => print(v) panic(e) => print(e) }}")
        code.extend(["}", "z = 0.0", "check(-1.0 / z)", "check(1.0 / z)", "check(z / z)"])
        expected = []
        for value in values:
            if math.isfinite(value):
                code.append(f"check({value!r})")
            for bits, signed in kinds:
                start = -(1 << (bits - 1)) if signed else 0
                if -(2**63) <= value < 2**64:
                    reduced = (int(value) - start) % (1 << bits) + start
                    expected.append(str(reduced) if int(value) == reduced else "CastOutOfRange")
                    expected.append(str(reduced))
                else:
                    expected.extend(["CastOutOfRange", "CastOutOfRange"])
        self.output("\n".join(code), "\n".join(expected) + "\n")

    def test_floating_conversions(self):
        rng = random.Random(8300131)
        code = ["check(uint64 x) { print((float) x, (double) x) }"]
        values = [0, 1, 2**53 + 1, 2**63, 2**63 + 1, 2**64 - 1]
        values.extend(rng.randrange(2**64) for _ in range(150))
        for value in values:
            code.append(f"check({value})")
        self.source("\n".join(code))
        lines = self.command("run").stdout.splitlines()
        self.assertEqual(len(lines), len(values))
        for value, line in zip(values, lines):
            single, double = map(float, line.split())
            self.assertEqual(struct.pack("f", single), struct.pack("f", value))
            self.assertEqual(double, float(value))

    def test_floating_comparisons(self):
        values = [0.0, -0.0, -1.0, 2.0, math.inf, -math.inf, math.nan]
        code = ["""
z = 0.0
values = [0.0, -0.0, -1.0, 2.0, 1.0 / z, -1.0 / z, z / z]
for a in values {
    for b in values {
        print(a == b, a != b, a < b, a > b, a <= b, a >= b)
    }
}
"""]
        expected = []
        for a in values:
            for b in values:
                expected.append(" ".join(str(x).lower() for x in [a == b, a != b, a < b, a > b, a <= b, a >= b]))
        self.output("".join(code), "\n".join(expected) + "\n")

    def test_integer_fraction(self):
        for ty, top in [("int16", 32767), ("uint16", 65535), ("int", 2147483647), ("uint32", 4294967295)]:
            code = [f"check({ty} x, {ty} y) {{ print(x / y) }}"]
            values = [0, 1, 3, top, top // 2]
            expected = []
            for x in values:
                for y in values[1:]:
                    code.append(f"check({x}, {y})")
                    expected.append(x / y)
            self.source("\n".join(code))
            actual = list(map(float, self.command("run").stdout.splitlines()))
            precision = "f" if top < 65536 else "d"
            self.assertEqual([struct.pack(precision, x) for x in expected],
                             [struct.pack(precision, x) for x in actual])

    def test_inclusive_endpoints(self):
        cases = []
        expected = []
        for width in [8, 16, 32, 64]:
            for sign in ["", "u"]:
                ty = f"{sign}int{width}"
                low = 0 if sign else -(1 << (width - 1))
                high = low + (1 << width) - 1
                cases.append(f"""
visit_{ty}({ty} lo, {ty} hi) {{
    for value in lo..hi {{
        print(value)
        value = 0
        continue
    }}
}}
""")
                for start, stop in [(low, low + 2), (high - 2, high), (high, high), (high, low)]:
                    cases.append(f"visit_{ty}({start}, {stop})")
                    expected.extend(str(x) for x in range(start, stop + 1))
        self.output("\n".join(cases), "\n".join(expected) + "\n")

    def test_unboxed_lists(self):
        for ty, values in [
            ("bool", [True, False, True, False]),
            ("int8", [-128, -101, -7, 127]),
            ("uint8", [255, 254, 253, 252]),
            ("int16", [-32768, -456, 789, 32767]),
            ("uint16", [65535, 0, 65432, 321]),
            ("int32", [-2147483648, -123456, 65536, 2147483647]),
            ("uint32", [4294967295, 123456, 123, 321]),
            ("int64", [-9223372036854775808, 123456789, -65432, 9223372036854775807]),
            ("uint64", [18446744073709551615, 0, 1, 9223372036854775808]),
            ("float", [-1.5, -0.0, 1.25, 12.625]),
            ("double", [-1.5, -0.0, 1.25, 12.625]),
        ]:
            with self.subTest(ty=ty):
                self.output(f"""
transfer(list({ty}) source) {{
    list({ty}) dest = []
    for i in 1..33 {{
        for element in source {{
            dest.append(element)
        }}
    }}
    for element in dest[3:12] {{ print(element) }}
    for element in dest[:] {{
        if element == source[0] {{ break }}
        print(element)
    }}
    print(dest[-1])
}}
list({ty}) items = {str(values).lower()}
transfer(items)
""", "".join(str(x).lower() + "\n" for x in (values * 33)[3:12] + [values[-1]]))

    @staticmethod
    def tail(values):
        out = []
        for element in reversed(values):
            if element == values[0]:
                break
            out.append(element)
        return out

    def test_caller_saved_values(self):
        self.output("""
f(wrap int seed, int count) {
    list(wrap int) ys = []
    for i in 1..count {
        seed = seed * 1664525 + 1013904223
        ys.append(seed)
    }
    wrap int sum = 0
    for y in ys { sum += y }
    print(sum == ys.sum(), sum, (int64) sum)
    return seed
}
print(f(12345, 60000))
""", self.lcg(12345, 60000))

    def test_register_scalar_calls_in_mixed_native_image(self):
        self.source("""
quotient(int a, int b) { return a / b }
blend(float a, double b) { return (double)a + b }
checksum(wrap int a, wrap int b, wrap int c, wrap int d, wrap int e, wrap int f) {
    return a+b+c+d+e+f
}
show() {
    n = int.parse(read_line(stdin))
    ebx int keep = 23
    print(checksum(1,2,3,4,5,6), blend(1.25, 2.5), keep)
    match quotient(42, n) { ok(v) => print(v) panic(p) => print(p) }
}
show()
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                lowering = self.command("lower", target).stdout
                self.assertIn(b"call checksum, scalar register ABI", lowering)
                self.assertIn(b"call blend, scalar register ABI", lowering)
                self.assertIn(b"call quotient, scalar register ABI", lowering)
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertRegex(listing, rb"call [^\n]+ <checksum>\n(?:[^\n]*\n){0,4}[^\n]*test edx, edx")
                first = (self.work / "main").read_bytes()
                self.command("build", target, "-j4")
                self.assertEqual((self.work / "main").read_bytes(), first)
                if level < 4:
                    self.assertEqual(self.command("run", target, stdin=b"2\n").stdout, b"21 3.75 23\n21.0\n")
                    self.assertEqual(self.command("run", target, stdin=b"0\n").stdout, b"21 3.75 23\nDivisionByZero\n")

    def test_register_scalar_call_mixed_integer_and_real_registers(self):
        self.source("""
mix(wrap int a, wrap int b, wrap int c, wrap int d, wrap int e, wrap int f,
    float g, double h, float i, double j, float k, double l, float m, double n) {
    return (double)(a+b+c+d+e+f) + g+h+i+j+k+l+m+n
}
show(tainted str ignored) { print(ignored, mix(1,2,3,4,5,6,0.5,1.5,2.5,3.5,4.5,5.5,6.5,7.5)) }
show(read_line(stdin))
""")
        self.assertIn(b"call mix, scalar register ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"label\n").stdout, b"label 53.0\n")

    def test_register_scalar_call_spills_with_pinned_frame_base(self):
        self.source("""
mix(wrap int a, wrap int b, wrap int c, wrap int d, wrap int e, wrap int f, wrap int g, wrap int h,
    float i, float j, float k, float l, float m, float n, float o, float p, float q, float r) {
    return (double)(a+b+c+d+e+f+g+h) + i+j+k+l+m+n+o+p+q+r
}
show() {
    value = int.parse(read_line(stdin))
    wrap int x = (wrap int)value
    float y = (float)value
    ebx int keep = 23
    print(mix(x,x+1,x+2,x+3,x+4,x+5,x+6,x+7,y+0.5,y+1.5,y+2.5,y+3.5,
              y+4.5,y+5.5,y+6.5,y+7.5,y+8.5,y+9.5), keep)
}
show()
""")
        self.assertIn(b"call mix, scalar register ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"96.0 23\n")

    def test_nested_register_scalar_calls_propagate_failure(self):
        self.source("""
add1(int n) { return n+1 }
twice(int n) { return add1(add1(n)) }
outer(int n) { return twice(n)+1 }
show() {
    n = int.parse(read_line(stdin))
    match outer(n) { ok(v) => print(v) panic(p) => print(p) }
}
show()
""")
        report = self.command("lower").stdout
        for name in (b"add1", b"twice", b"outer"):
            self.assertIn(b"call " + name + b", scalar register ABI", report)
        self.assertEqual(self.command("run", stdin=b"39\n").stdout, b"42\n")
        self.assertEqual(self.command("run", stdin=b"2147483647\n").stdout, b"IntegerOverflow\n")

    def test_register_scalar_calls_max_argument_count_and_result_preservation(self):
        names = [f"a{i}" for i in range(64)]
        parameters = ", ".join(f"wrap int {name}" for name in names)
        arguments = ", ".join(str(i + 1) for i in range(64))
        self.source(f"""
many({parameters}) {{ return {"+".join(names)} }}
maybe(int n) {{ if n == 0 {{ return none }}; return n*3 }}
show() {{
    target = 41
    n = int.parse(read_line(stdin))
    match target = maybe(n) {{ ok(_) => print(target) none => print(target) }}
    print(many({arguments}))
}}
show()
""")
        report = self.command("lower").stdout
        self.assertIn(b"call many, scalar register ABI", report)
        self.assertIn(b"call maybe, scalar register ABI", report)
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"41\n2080\n")
        self.assertEqual(self.command("run", stdin=b"2\n").stdout, b"6\n2080\n")

    def test_register_scalar_call_respects_stack_budget(self):
        for budget, expected in ((359, b"StackOverflow\n"), (360, b"42\n")):
            with self.subTest(budget=budget):
                self.source(f"""
leaf(wrap int x) {{ return x + 1 }}
tight(wrap int x) stack({budget}) {{ return leaf(x) }}
match tight(41) {{ ok(v) => print(v) panic(p) => print(p) }}
""")
                self.assertIn(b"call leaf, scalar register ABI", self.command("lower").stdout)
                self.assertEqual(self.command("run").stdout, expected)

    def test_nested_scalar_frame_stack_accounting(self):
        for budget, expected in ((527, b"StackOverflow\n"), (528, b"42\n")):
            with self.subTest(budget=budget):
                self.source(f"""
leaf(wrap int x) {{ return x + 1 }}
mid(wrap int x) {{ return leaf(x) }}
tight(wrap int x) stack({budget}) {{ return mid(x) }}
match tight(41) {{ ok(v) => print(v) panic(p) => print(p) }}
""")
                report = self.command("lower").stdout
                self.assertIn(b"call leaf, scalar register ABI", report)
                self.assertIn(b"call mid, scalar register ABI", report)
                self.assertEqual(self.command("run").stdout, expected)

    def test_register_scalar_call_fallback_and_incremental_abi_change(self):
        source = """
sum7(wrap int a, wrap int b, wrap int c, wrap int d, wrap int e, wrap int f, wrap int g) {
    return a+b+c+d+e+f+g
}
leaf(wrap int v) { return v+1 }
tail(wrap int v) { become leaf(v) }
show(list(int) items) { print(items, sum7(1,2,3,4,5,6,7), leaf(41)) }
show([1,2])
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"[1, 2] 28 42\n")
        report = self.command("lower").stdout
        self.assertIn(b"call sum7, scalar register ABI", report)
        self.assertNotIn(b"call leaf, scalar register ABI", report)
        self.source(source.replace("tail(wrap int v) { become leaf(v) }\n", ""))
        self.assertIn(b"call leaf, scalar register ABI", self.command("lower").stdout)
        self.command("build")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, b"[1, 2] 28 42\n")

    def test_register_scalar_abi_cache_pre_flow_eligibility(self):
        declarations = """
dataclass Pair { int a; int b }
with_pair(int n) {
    p = Pair(n, 2)
    return p.a+p.b
}
leaf(wrap int n) { return n+1 }
"""
        self.source(declarations + "print([1,2])\n")
        self.command("build", "-j4")
        self.source(declarations + "print([1,2], with_pair(4), leaf(41))\n")
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        report = self.command("lower").stdout
        self.assertIn(b"call leaf, scalar register ABI", report)
        self.assertIn(b"call with_pair, scalar register ABI", report)
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, b"[1, 2] 6 42\n")

    def test_aggregate_register_arguments_preserve_values_and_failures(self):
        source = """
struct Pair { int a; int b }
struct Mixed { float x; int y; double z }
struct Nested { Pair item; float extra }
struct Large { int64 a; int64 b; int64 c }
noinline sum(Pair p) { return p.a+p.b }
noinline changed(Pair p) { p.a += 7; return p.a+p.b }
noinline blend(Mixed p) { return (double)p.x + p.y + p.z }
noinline nested(Nested p) { return (double)p.item.a + p.item.b + p.extra }
noinline large(Large p) { return p.a+p.b+p.c }
noinline relay(Pair p) { return sum(p) + changed(p) }
show() {
    n = read_int(stdin)
    p = Pair(n, 3)
    match relay(p) { ok(v) => print(v) panic(e) => print(e) }
    print(p.a, blend(Mixed(1.25,4,2.5)), nested(Nested(Pair(3,6),0.5)), large(Large(1,2,3)))
}
show()
"""
        self.source(source)
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                lowering = self.command("lower", target).stdout
                for name in (b"sum", b"changed", b"blend", b"nested", b"relay"):
                    self.assertIn(b"noinline " + name + b", aggregate register ABI", lowering)
                self.assertNotIn(b"noinline large, aggregate register ABI", lowering)
                self.command("build", "--no-cache", "-j1", target)
                direct = (self.work / "main").read_bytes()
                self.command("build", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), direct)
                if level < 4:
                    self.assertEqual(self.command("run", target, stdin=b"5\n").stdout, b"23\n5 7.75 9.5 6\n")
                    self.assertEqual(self.command("run", target, stdin=b"2147483647\n").stdout,
                                     b"IntegerOverflow\n2147483647 7.75 9.5 6\n")

    def test_aggregate_register_arguments_mixed_overflow_and_slot_limit(self):
        for count in (7, 16, 32, 33):
            with self.subTest(count=count):
                params = ", ".join(f"Pair p{i}" for i in range(count))
                terms = "+".join(f"p{i}.x+p{i}.y" for i in range(count))
                args = ", ".join(f"Pair({i}.5,{i})" for i in range(count))
                self.source("""struct Pair { double x; int y }
noinline collect(""" + params + ") { return " + terms + " }\n" +
                            "print([1], collect(" + args + "))\n")
                lowering = self.command("lower").stdout
                if count <= 32:
                    self.assertIn(b"noinline collect, aggregate register ABI", lowering)
                else:
                    self.assertNotIn(b"noinline collect, aggregate register ABI", lowering)
                total = count * (count - 1) + count / 2
                self.assertEqual(self.command("run").stdout, f"[1] {total}\n".encode())

    def test_aggregate_register_results_native_layout_and_outcomes(self):
        self.source("""
struct Pair { int a; int b }
struct Mixed { float x; int y; double z }
struct Real { float a; float b; double c }
struct Wide { int64 a; uint64 b }
struct Tiny { int8 a; uint16 b; bool c; int16 d }
struct Large { int64 a; int64 b; int64 c }
noinline pair(int n) { return Pair(n, n+1) }
noinline mixed(int n) { return Mixed(1.25, n, 2.5) }
noinline real() { return Real(1.25, -2.5, 3.75) }
noinline wide() { return Wide(-123456789012345, 9876543210987654321) }
noinline tiny() { return Tiny(-13, 65530, true, -32000) }
noinline large() { return Large(1, 2, 3) }
noinline relay(int n) { return pair(n) }
noinline accept(Pair p) { return p.a+p.b }
show() {
    n = read_int(stdin)
    target = Pair(11, 23)
    match relay(n) { ok(v) => print(v.a, v.b) panic(e) => print(e, target.a, target.b) }
    m = mixed(n)
    r = real()
    w = wide()
    t = tiny()
    l = large()
    print(m.x,m.y,m.z,r.a,r.b,r.c,w.a,w.b,t.a,t.b,t.c,t.d,l.a,l.b,l.c,accept(Pair(3,4)))
}
show()
""")
        for level in (1,2,3,4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                lowering = self.command("lower", target).stdout
                for name in (b"pair", b"mixed", b"real", b"wide", b"tiny", b"relay", b"accept"):
                    self.assertIn(b"noinline " + name + b", aggregate register ABI", lowering)
                self.assertIn(b"noinline large, aggregate register ABI", lowering)
                self.command("build", "--no-cache", "-j1", target)
                direct = (self.work / "main").read_bytes()
                self.command("build", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), direct)
                if level < 4:
                    end = b" 2.5 1.25 -2.5 3.75 -123456789012345 9876543210987654321 -13 65530 true -32000 1 2 3 7\n"
                    self.assertEqual(self.command("run", target, stdin=b"5\n").stdout,
                                     b"5 6\n1.25 5" + end)
                    self.assertEqual(self.command("run", target, stdin=b"2147483647\n").stdout,
                                     b"IntegerOverflow 11 23\n1.25 2147483647" + end)

    def test_aggregate_register_results_spilled_arguments_and_pinned_base(self):
        self.source("""
struct Wide { int64 a; int64 b }
noinline mix(int a,int b,int c,int d,int e,int f,int g,int h,
             float i,float j,float k,float l,float m,float n,float o,float p,float q,float r) {
    return Wide((int64)(a+b+c+d+e+f+g+h), (int64)((i+j+k+l+m+n+o+p+q+r)/a))
}
show() {
    x = read_int(stdin)
    ebx int keep = 23
    match mix(x,2,3,4,5,6,7,8,1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0) {
        ok(v) => print(v.a,v.b,keep)
        panic(e) => print(e,keep)
    }
}
show()
""")
        self.assertIn(b"noinline mix, aggregate register ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"36 55 23\n")
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"CastOutOfRange 23\n")

    def test_aggregate_register_results_incremental_layout_change(self):
        initial = """
struct Pair { int a; int b }
noinline make(int x) { return Pair(x,x+1) }
p = make(read_int(stdin))
print(p.a,p.b)
"""
        self.source(initial)
        self.assertEqual(self.command("run", stdin=b"5\n").stdout, b"5 6\n")
        self.command("build", "-j4")
        self.source(initial.replace("int a; int b", "double a; double b").replace("Pair(x,x+1)", "Pair((double)x,(double)x+0.5)"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run", stdin=b"5\n").stdout, b"5.0 5.5\n")

    def test_aggregate_real_results_native_conversion_boundaries(self):
        self.source("""
struct Real { float a; double b }
noinline cast(uint64 v) { return Real((float)v, (double)v) }
run() {
    list(uint64) values = [0,16777217,9007199254740993,18446744073709551615]
    for n in values {
        r = cast(n)
        print(r.a, r.b)
    }
}
run()
""")
        self.assertIn(b"noinline cast, aggregate register ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout,
                         b"0.0 0.0\n16777216.0 16777217.0\n9007199000000000.0 9007199254740992.0\n"
                         b"1.8446744e+19 1.8446744073709552e+19\n")

    def test_large_aggregate_caller_result_layout_and_nested_failure(self):
        self.source("""
struct Pair { int a; int b }
struct Big { int8 a; uint16 b; double c; Pair p; int64 d; float e }
noinline make(int n, float f) { return Big(-13, 65530, 2.5, Pair(n,n+1), -123456789012345, f) }
noinline relay(int n, float f) { return make(n,f) }
show() {
    x = read_int(stdin)
    ebx int keep = 23
    match relay(x,1.25) {
        ok(v) => print(v.a,v.b,v.c,v.p.a,v.p.b,v.d,v.e,keep)
        panic(e) => print(e,keep)
    }
}
show()
""")
        for level in (1,2,3,4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                lowering = self.command("lower", target).stdout
                self.assertIn(b"noinline make, aggregate register ABI", lowering)
                self.assertIn(b"noinline relay, aggregate register ABI", lowering)
                listing = self.command("build", "--asm", "--no-cache", "-j1", target).stdout
                relay = listing.split(b"relay:\n", 1)[1].split(b"make:\n", 1)[0]
                self.assertIn(b"mov r11, r13", relay)
                direct = (self.work / "main").read_bytes()
                self.command("build", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), direct)
                if level < 4:
                    self.assertEqual(self.command("run", target, stdin=b"5\n").stdout,
                                     b"-13 65530 2.5 5 6 -123456789012345 1.25 23\n")
                    self.assertEqual(self.command("run", target, stdin=b"2147483647\n").stdout,
                                     b"IntegerOverflow 23\n")

    def test_typed_argument_frames_for_runtime_using_functions(self):
        self.source("""
struct Pair { int a; int b }
noinline show(Pair p, double x) {
    values = [p.a,p.b]
    print(values, x)
    return values.sum()
}
noinline message(int n) { return "value=" + str(n) }
noinline divide(int n) {
    values = [n, 2]
    return 10 / values[0]
}
run() {
    n = read_int(stdin)
    ebx int keep = 23
    p = Pair(n, 7)
    print(show(p,1.25), p.a, message(n), keep)
    match divide(n) { ok(v) => print(v) panic(e) => print(e) }
}
run()
""")
        for level in (1,2,3,4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                lowering = self.command("lower", target).stdout
                for name in (b"show", b"message", b"divide"):
                    self.assertIn(b"noinline " + name + b", typed argument frame ABI", lowering)
                listing = self.command("build", "--asm", "--no-cache", "-j1", target).stdout
                body = listing.split(b"show:\n", 1)[1].split(b"\n_start:", 1)[0]
                self.assertNotIn(b"<rt_enter>", body.split(b"\nmessage:", 1)[0])
                direct = (self.work / "main").read_bytes()
                self.command("build", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), direct)
                if level < 4:
                    self.assertEqual(self.command("run", target, stdin=b"5\n").stdout,
                                     b"[5, 7] 1.25\n12 5 value=5 23\n2.0\n")
                    self.assertEqual(self.command("run", target, stdin=b"0\n").stdout,
                                     b"[0, 7] 1.25\n7 0 value=0 23\nDivisionByZero\n")

    def test_typed_argument_frame_tail_edge_cache_transition(self):
        declarations = """
noinline show(int n) { print(n); return n+1 }
relay(int n) { become show(n) }
"""
        tail = declarations + "print(relay(21), [1])\n"
        self.source(tail)
        report = self.command("lower").stdout
        self.assertIn(b"tail jump show, native word exchange", report)
        self.assertIn(b"native word result packet", report)
        self.command("build", "-j4")
        tail_image = (self.work / "main").read_bytes()
        self.assertEqual(self.command("run").stdout, b"21\n22 [1]\n")
        self.source(declarations.replace("relay(int n) { become show(n) }\n", "") + "print(show(21), [1])\n")
        report = self.command("lower").stdout
        self.assertIn(b"noinline show, typed argument frame ABI", report)
        self.assertNotIn(b"native word result packet", report)
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, b"21\n22 [1]\n")
        self.source(tail)
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), tail_image)
        self.assertEqual(self.command("run").stdout, b"21\n22 [1]\n")

    def test_whole_text_typed_arguments_and_view_fallback(self):
        self.source("""
noinline length(tainted str text) { return text.len() }
noinline length_static(str text) { return text.len() }
noinline parse_number(tainted str text) { return int.parse(text) }
noinline show(tainted str text) { print(text) }
noinline escape(tainted str text) { return text }
run() {
    text = read_line(stdin)
    print(length(text), length_static("abc"))
    match parse_number(text) { ok(n) => print(n) err(e) => print(e) }
    show(text)
    print(escape(text))
}
run()
""")
        report = self.command("lower").stdout
        for name in (b"length", b"length_static", b"parse_number", b"show"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI", report)
        self.assertNotIn(b"noinline escape, typed argument frame ABI", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_parse_whole_int>", listing)
        self.assertEqual(self.command("run", stdin=b"123\n").stdout, b"3 3\n123\n123\n123\n")
        self.assertEqual(self.command("run", stdin=b"x\n").stdout, b"1 3\nInvalidInteger\nx\nx\n")
        self.source("""
noinline length(tainted str text) { return text.len() }
run() {
    text = read_line(stdin)
    view = text[1:4]
    print(length(text), length(view))
}
run()
""")
        self.assertIn(b"noinline length, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abcdef\n").stdout, b"6 3\n")
        listing = self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>",listing)
        self.assertNotIn(b"<rt_copy_whole_text>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)

    def test_borrowed_text_span_predicates_and_whole_argument_parity(self):
        self.source("""
noinline inspect(tainted str text, str query) {
    print(text,text.len(),text.count("b"),text.count(query),text == query,text.startswith(query),query in text,text.index("z") ?? -1)
}
noinline whole_len(tainted str text) { return text.len() }
consume() {
    text = read_line(stdin)
    inspect(text[1:4],"bc")
    inspect(text,"bc")
    inspect(text[2:2],"")
    print(whole_len(text))
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline inspect, typed argument frame ABI, 16-byte borrowed text span", report)
        self.assertIn(b"noinline whole_len, typed argument frame ABI, borrowed text leaf", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        for name in (b"compare", b"affix", b"count", b"contains", b"find"):
            self.assertIn(b"<rt_" + name + b"_text_span", listing)
        self.assertIn(b"<rt_print_text_span>", listing)
        self.assertEqual(self.command("run", stdin=b"abcabc\n").stdout,
                         b"bca 3 1 1 false true true -1\nabcabc 6 2 2 false false true -1\n 0 0 1 true true true -1\n6\n")

    def test_outgoing_text_span_borrows_live_view_owner(self):
        self.source("""
noinline parse_number(tainted str text) { return int.parse(text) }
consume() {
    text = read_line(stdin)
    window = text[1:3]
    wrap int total = 0
    for i in 1..16 { total += (wrap int)parse_number(window) }
    print(total, text)
}
consume()
""")
        self.assertIn(b"noinline parse_number, typed argument frame ABI, 16-byte borrowed text span", self.command("lower").stdout)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_copy>", listing)
        self.assertNotIn(b"<rt_copy_whole_text>", listing)
        self.assertEqual(self.command("run", stdin=b"x42y\n").stdout, b"672 x42y\n")

    def test_borrowed_full_text_subview_needs_no_view_helper(self):
        self.source("""
noinline full(str text) { return text[:].len() }
print(full("abc"))
""")
        self.assertIn(b"16-byte borrowed text subview", self.command("lower").stdout)
        self.assertNotIn(b"<rt_view_text_span>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout, b"3\n")

    def test_borrowed_text_subviews_forward_whole_and_span(self):
        self.source("""
noinline inspect(tainted str text) { print(text,text.len(),text.count("b")) }
noinline relay(tainted str text, int n) {
    view = text[1:n]
    inspect(view)
    inspect(text[:])
}
consume() {
    text = read_line(stdin)
    relay(text,4)
    relay(text[1:5],3)
    print(text)
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline relay, typed argument frame ABI, 16-byte borrowed text span", report)
        self.assertIn(b"noinline inspect, typed argument frame ABI, 16-byte borrowed text span", report)
        self.assertIn(b"16-byte borrowed text subview", report)
        self.assertIn(b"<rt_view_text_span>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run", stdin=b"abcabc\n").stdout,
                         b"bca 3 1\nabcabc 6 2\nca 2 0\nbcab 4 2\nabcabc\n")

    def test_borrowed_text_whole_header_and_owned_join(self):
        self.source("""
noinline decorate(str text, int n) {
    view = text[1:n]
    return "[" + view + "]"
}
run(int n) {
    text = "abcabc"
    print(decorate(text,n),text)
}
run(4)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline decorate, typed argument frame ABI, whole-text result", report)
        self.assertNotIn(b"noinline decorate, typed argument frame ABI, whole-text result, 16-byte borrowed text span", report)
        self.assertIn(b"16-byte borrowed text subview", report)
        self.assertEqual(self.command("run").stdout, b"[bca] abcabc\n")

    def test_borrowed_utf8_subview_checks_both_endpoints(self):
        self.source("""
noinline measure(utf8 text, int lo, int hi) { return text[lo:hi].len() }
print(measure("héllo",0,3))
match measure("héllo",3,2) { ok(v) => print(v) err(e) => print(e) }
match measure("héllo",2,2) { ok(v) => print(v) err(e) => print(e) }
print(measure("héllo",3,3))
""")
        self.assertIn(b"noinline measure, typed argument frame ABI", self.command("lower").stdout)
        self.assertIn(b"16-byte borrowed text subview", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"3\nInvalidEncoding\nInvalidEncoding\n0\n")

    def test_borrowed_text_subview_escape_and_owned_source_layout(self):
        self.source("""
noinline escape(str text) { return text[1:] }
noinline other(str prefix, int n) {
    text = prefix + str(n)
    print(prefix.startswith(text[1:]))
}
run(int n) {
    text = "x" + str(n)
    print(escape(text))
    other(text,n)
}
run(42)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline escape, typed argument frame ABI", report)
        self.assertIn(b"noinline other, typed argument frame ABI", report)
        self.assertIn(b"16-byte borrowed text subview", report)
        self.assertNotIn(b"16-byte owned text slice", report)
        self.assertEqual(self.command("run").stdout, b"42\nfalse\n")

    def test_unique_whole_text_result_transfer_and_forwarding(self):
        self.source("""
noinline join(str a,str b) {return a+b}
noinline relay(str a,str b) {return join(a,b)}
noinline length(str a) {return a.len()}
print(length(relay("alpha","beta")))
_=join("a","b")
""")
        for target in ("--target=v1","--target=v3"):
            self.assertEqual(self.command("run",target).stdout,b"9\n")
            report=self.command("lower",target).stdout
            self.assertEqual(report.count(b"statically unique result owner"),3)
            asm=self.command("build","--asm","--no-cache",target).stdout
            self.assertIn(b"<rt_move_unique_whole_text>",asm)
            self.assertIn(b"<rt_drop_unique_whole_text>",asm)
            for helper in (b"<rt_move_whole_text>",b"<rt_copy_whole_text>",b"<rt_drop_whole_text>"):
                self.assertNotIn(helper,asm)
        # Read-only aliases have a closed static lifetime; they borrow
        # one header pointer and do not retain or duplicate the string.
        self.source("""
noinline join(str a,str b) {return a+b}
noinline length(str a) {return a.len()}
x=join("alpha","beta")
print(x,length(x))
""")
        self.assertEqual(self.command("run").stdout,b"alphabeta 9\n")
        self.assertIn(b"statically unique result owner",self.command("lower").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_move_unique_whole_text>",asm)
        self.assertIn(b"<rt_drop_unique_whole_text>",asm)
        for helper in (b"<rt_move_whole_text>",b"<rt_copy_whole_text>",b"<rt_drop_whole_text>"):
            self.assertNotIn(helper,asm)
        (self.work / "main").unlink(missing_ok=True)
        self.reject("""
noinline join(str a,str b) {return a+b}
x=join("alpha","beta")
y=x
y += "!"
print(x,y)
""","use of moved value")

    def test_unique_whole_text_arguments_across_read_only_call_loops(self):
        self.source("""
noinline widen(tainted str text) { return utf16(text) }
noinline narrow(tainted utf16 text) { return str(text) }
noinline length(tainted utf16 text) { return text.len() }
consume() {
    text = read_line(stdin)
    tainted wrap int total = 0
    for i in 1..16 {
        wide = widen(text)
        total += (tainted wrap int)(length(wide) + narrow(wide).len())
    }
    print(total & 2147483647, text)
}
consume()
""")
        self.assertEqual(self.command("run",stdin="hé𐐨\n".encode()).stdout,"176 hé𐐨\n".encode())
        report=self.command("lower").stdout
        self.assertGreaterEqual(report.count(b"statically unique result owner"),2)
        self.assertIn(b"borrow whole-text header, statically bounded lifetime",report)
        asm=self.command("build","--asm","--no-cache").stdout
        for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
            self.assertNotIn(helper,asm)

    def test_text_slice_last_use_before_growth(self):
        self.source("""
noinline inspect(tainted str text) { print(text,text.len(),text.count("b")) }
consume() {
    text = read_line(stdin)
    first = text[1:4]
    second = first[1:]
    print(first,second)
    inspect(second)
    text += "!"
    print(text)
}
consume()
""")
        report = self.command("lower").stdout
        self.assertEqual(report.count(b"16-byte borrowed text subview"),2)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>", listing)
        for helper in (b"<rt_view_words>", b"<rt_view_text_owned_whole>", b"<rt_view_text_owned_slice>",
                       b"<rt_copy_slice>", b"<rt_drop_slice>", b"<rt_copy_whole_text>"):
            self.assertNotIn(helper, listing)
        self.assertNoTextHelper(b"<rt_clone_native_text>", listing)
        self.assertEqual(self.command("run", stdin=b"abcabc\n").stdout, b"bca ca\nca 2 0\nabcabc!\n")

    def test_text_loan_selects_the_owner_generation(self):
        self.source("""
consume() {
    text=read_line(stdin)
    text += "abc"
    first=text[1:4]
    second=first[1:]
    print(first,second)
    text += "!"
    print(text)
}
consume()
""")
        self.assertEqual(self.command("run",stdin=b"xy\n").stdout,b"yab ab\nxyabc!\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"16-byte borrowed text subview"),2)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_drop_unique_whole_text>",asm)
        self.assertNotIn(b"<rt_view_text_owned_whole>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)

    def test_owned_text_slice_moves_last_use_and_checks_utf8(self):
        self.source("""
noinline join(str a, str b) { return a+b }
cut(str a, str b, int n) { print(join(a,b)[:n][1:]) }
cut("abc","def",5)
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_move_view_text_owned_whole>", listing)
        self.assertNotIn(b"<rt_move_view_text_owned_slice>", listing)
        self.assertGreaterEqual(listing.count(b"<rt_view_text_span>"), 2)
        self.assertIn(b"<rt_move_unique_whole_text>", listing)
        for helper in (b"<rt_copy_whole_text>", b"<rt_move_whole_text>", b"<rt_drop_whole_text>", b"<rt_drop_slice>"):
            self.assertNotIn(helper, listing)
        self.assertEqual(self.command("run").stdout, b"bcde\n")
        self.source("""
noinline join(utf8 a, utf8 b) { return a+b }
cut(utf8 a, utf8 b, int n) {
    text = join(a,b)
    match text[:n] { err(e) => print(e) ok(value) => print(value) }
    print(text)
}
cut("hé","llo",2)
cut("hé","llo",3)
""")
        report = self.command("lower").stdout
        self.assertIn(b"16-byte borrowed text subview", report)
        self.assertIn(b"statically unique result owner", report)
        self.assertNotIn(b"16-byte owned text slice", report)
        self.assertEqual(self.command("run").stdout, "InvalidEncoding\nhéllo\nhé\nhéllo\n".encode())

    def test_local_borrowed_text_nested_windows_against_byte_slices(self):
        self.source("""
consume() {
    text = read_line(stdin)
    for lo in 0..7 {
        for hi in 0..7 {
            first = text[lo:hi]
            for next in 0..7 {
                second = first[next:]
                print(first.len(),second.len(),second.count("b"))
            }
        }
    }
}
consume()
""")
        self.assertEqual(self.command("lower").stdout.count(b"16-byte borrowed text subview"), 2)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_view_text_owned_whole>", listing)
        self.assertNotIn(b"<rt_view_text_owned_slice>", listing)
        self.assertNotIn(b"<rt_copy_slice>", listing)
        self.assertNotIn(b"<rt_drop_slice>", listing)
        text = b"abcabc"
        expected = []
        for lo in range(8):
            for hi in range(8):
                first = text[lo:hi]
                for offset in range(8):
                    second = first[offset:]
                    expected.append(f"{len(first)} {len(second)} {second.count(b'b')}\n".encode())
        for target in ("--target=x86-64-v1", "--target=x86-64-v3"):
            self.assertEqual(self.command("run", target, stdin=text + b"\n").stdout, b"".join(expected))

    def test_local_text_loan_rejects_owner_replacement_across_iterations(self):
        self.reject("""
consume() {
    text = read_line(stdin)
    saved = text[1:4]
    for i in 1..2 {
        text = read_line(stdin)
        print(saved,text)
        saved = text[1:4]
    }
    print(saved)
}
consume()
""", "cannot be used after its source")
        source = """
consume() {
    text = read_line(stdin)
    saved = copy(text[1:4])
    for i in 1..2 {
        text = read_line(stdin)
        print(saved,text)
        saved = copy(text[1:4])
    }
    print(saved)
}
consume()
"""
        self.source(source)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertEqual(self.command("run", stdin=b"abcdef\nghijkl\nmnopqr\n").stdout,
                         b"bcd ghijkl\nhij mnopqr\nnop\n")
        self.assertNotIn(b"<rt_drop_slice>",listing)
        self.assertNotIn(b"<rt_move_view_text_owned_whole>",listing)

    def test_borrowed_utf8_span_keeps_encoding_checks(self):
        self.source("""
noinline show(tainted utf8 text) { print(text,text.len(),text.count("é"),text.startswith("h")) }
consume() {
    utf8 text = "héllo"
    n = read_int(stdin)
    show(text[:n])
}
consume()
""")
        self.assertIn(b"noinline show, typed argument frame ABI, 16-byte borrowed text span", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"3\n").stdout, "hé 3 1 true\n".encode())
        self.assertIn(b"err at line 6: InvalidEncoding", self.command("run", stdin=b"2\n", status=1).stderr)

    def test_borrowed_text_span_alias_forwarding_and_parse(self):
        self.source("""
noinline parse_number(tainted str text) { return int.parse(text) }
noinline relay(tainted str text, bool other) {
    saved = text
    if other { saved = "7" }
    return parse_number(saved)
}
noinline first(tainted str text) { return relay(text,false) }
consume() {
    text = read_line(stdin)
    print(first(text),relay(text[1:3],false),relay(text[1:3],true))
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline first, typed argument frame ABI", report)
        self.assertIn(b"noinline relay, typed argument frame ABI, 16-byte borrowed text span", report)
        self.assertIn(b"noinline parse_number, typed argument frame ABI, 16-byte borrowed text span", report)
        self.assertEqual(self.command("run", stdin=b"1234\n").stdout, b"1234 23 7\n")

    def test_borrowed_text_span_join_owned_result_and_growth(self):
        self.source("""
noinline decorate(tainted str text) {
    saved = "[" + text + "]"
    saved += text
    return saved
}
consume() {
    text = read_line(stdin)
    print(decorate(text[1:4]), decorate(text))
}
consume()
""")
        self.assertIn(b"noinline decorate, typed argument frame ABI, whole-text result, 16-byte borrowed text span", self.command("lower").stdout)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_concat_text_spans>", listing)
        self.assertTextHelper(b"<rt_extend_text_spans>", listing)
        self.assertEqual(self.command("run", stdin=b"abcabc\n").stdout, b"[bca]bca [abcabc]abcabc\n")

    def test_native_wide_views_and_retained_results(self):
        self.source("""
noinline inspect(tainted utf16 text) {
    print(text, text.len(), text.count(utf16("𐐨")), sep="|")
}
noinline cut(tainted str line) {
    wide = utf16(line)
    return copy(wide[1:3])
}
consume() {
    line = read_line(stdin)
    wide = utf16(line)
    view = wide[1:3]
    inspect(view)
    saved = cut(line)
    inspect(saved)
    print(str(saved), wide)
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_text_span16>", listing)
        self.assertTextHelper(b"<rt_clone_native_text16>", listing)
        self.assertIn(b"<rt_count_wide_span>", listing)
        self.assertNotIn(b"<rt_view_words>", listing)
        self.assertEqual(self.command("run", stdin="a𐐨b\n".encode()).stdout,
                         "𐐨|2|1\n𐐨|2|1\n𐐨 a𐐨b\n".encode())

    def test_native_wide_view_boundary_failure_and_growth(self):
        self.source("""
noinline cut(tainted str line) {
    wide = utf16(line)
    return copy(wide[2:3])
}
consume() {
    line = read_line(stdin)
    match cut(line) { err(e) => print(e) ok(x) => print(x) }
}
consume()
""")
        self.assertEqual(self.command("run", stdin="a𐐨b\n".encode()).stdout, b"InvalidEncoding\n")
        self.source("""
noinline grow(bool flag) {
    mut str input = "a𐐨b"
    if flag { input = "x𐐨y" }
    let initial = utf16(input)
    mut growable(utf16) text = initial
    let saved = copy(text[1:3])
    text += saved
    print(saved, text, text.len(), sep="|")
}
grow(false)
grow(true)
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_clone_native_text16>", listing)
        self.assertEqual(self.command("run").stdout, "𐐨|a𐐨b𐐨|6\n𐐨|x𐐨y𐐨|6\n".encode())

    def test_native_last_use_view_during_growth(self):
        code = """
noinline grow(str first, str second) {
    mut growable(str) text = first + second
    let view = text[1:3]
    text += view
    print(text)
}
grow("abc","de")
"""
        self.source(code)
        self.assertEqual(self.command("run").stdout, b"abcdebc\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_unique_extend_text_spans>", listing)
        self.assertIn(b"<rt_view_text_span>", listing)
        self.assertNotIn(b"<rt_drop_slice>", listing)
        self.assertNoTextHelper(b"<rt_clone_native_text>", listing)
        (self.work / "main").unlink(missing_ok=True)
        self.reject(code.replace("print(text)", "print(text, view)"),
                    "cannot be used after its source")

    def test_native_wide_predicates_preserve_code_unit_semantics(self):
        self.source("""
noinline inspect(tainted utf16 text, utf16 query) {
    print(text == query, text.startswith(query), text.endswith(query),
          text.count(query), query in text, text.index(query) ?? -1)
}
noinline order(utf16 a, utf16 b) { print(a > b, a == b, b < a) }
consume() {
    text = utf16(read_line(stdin))
    inspect(text, utf16("é"))
    inspect(text, utf16("z"))
    order(utf16("Ā"), utf16("ÿ"))
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"rt_compare_whole16", b"rt_affix_whole16", b"rt_find_whole16",
                       b"rt_count_whole16", b"rt_contains_whole16"):
            self.assertIn(b"<" + helper + b">", listing)
        self.assertNotIn(b"<rt_find_text16>", listing)
        self.assertEqual(self.command("run", stdin="é𐐨é\n".encode()).stdout,
                         b"false true true 2 true 0\nfalse false false 0 false -1\ntrue false true\n")

    def test_native_aggregate_text_predicates_use_whole_headers(self):
        self.source(r"""
struct Bytes { str text; str query }
struct Wide { utf16 text; utf16 query }
noinline inspect(Bytes b) {
    print(b.text==b.query,b.text>b.query,b.text.startswith(b.query),b.text.endswith(b.query),
          b.text.count(b.query),b.query in b.text,b.text.index(b.query) ?? -1)
}
noinline inspect_wide(Wide b) {
    print(b.text==b.query,b.text>b.query,b.text.startswith(b.query),b.text.endswith(b.query),
          b.text.count(b.query),b.query in b.text,b.text.index(b.query) ?? -1)
}
inspect(Bytes("ababa","ab"))
inspect(Bytes("",""))
inspect(Bytes("abc","z"))
inspect(Bytes("a\0b\0","\0"))
inspect_wide(Wide("é𐐨é","é"))
inspect_wide(Wide("Ā","ÿ"))
inspect_wide(Wide("",""))
""")
        expected = (b"false true true false 2 true 0\ntrue false true true 1 true 0\n"
                    b"false false false false 0 false -1\nfalse true false true 2 true 1\n"
                    b"false true true true 2 true 0\nfalse true false false 0 false -1\n"
                    b"true false true true 1 true 0\n")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target).stdout, expected)
            listing = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            for helper in (b"compare", b"affix", b"find", b"count", b"contains"):
                self.assertIn(b"<rt_" + helper + b"_whole", listing)
                self.assertIn(b"<rt_" + helper + b"_whole16>", listing)
                self.assertNotIn(b"<rt_" + helper + b"_text_span", listing)
            report = self.command("lower", "--target="+target).stdout
            for name in (b"inspect", b"inspect_wide"):
                self.assertIn(b"noinline " + name + b", typed argument frame ABI", report)
            for helper in (b"rt_find_text", b"rt_count_text", b"rt_compare_text", b"rt_substring", b"rt_affix"):
                for suffix in (b"", b"16", b"_auto", b"_target"):
                    self.assertNotIn(b"<" + helper + suffix + b">", listing)

    def test_flat_mixed_aggregate_borrowed_arguments(self):
        self.source("""
dataclass Data { tainted str text; list(int) xs }
dataclass Packet { int flag; Data data; tainted utf16 wide }
noinline measure(Packet p) {
    return p.flag + p.data.text.len() + p.data.xs[1] + p.wide.len()
}
noinline relay(Packet p) { return measure(p) }
run() {
    p = Packet(7,Data(read_line(stdin),[2,3,5]),utf16(read_line(stdin)))
    tainted int64 total = 0
    for i in 1..10 { total += relay(p) }
    print(total,p.data.text,p.data.xs[0],p.wide)
}
run()
""")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            self.assertEqual(self.command("run", *flags, stdin="abc\né𐐨\n".encode()).stdout,
                             "160 abc 2 é𐐨\n".encode())
            report = self.command("lower", *flags).stdout
            for name in (b"measure",b"relay"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI", report)
            listing = self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_drop_unique_packed>",b"<rt_drop_unique_whole_text>"):
                self.assertIn(helper,listing)
            for helper in (b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_copy>",b"<rt_drop>"):
                self.assertNotIn(helper,listing)
        self.source("""
dataclass Payload { tainted str_view text; int n }
noinline read(Payload p) { print(p.text,p.n,p.text[1:]) }
noinline relay(Payload p) { read(p) }
run() {
    text = read_line(stdin)
    p = Payload(text[1:4],7)
    relay(p)
    print(text)
}
run()
""")
        self.assertEqual(self.command("run",stdin=b"abcdef\n").stdout,b"bcd 7 cd\nabcdef\n")
        report = self.command("lower").stdout
        for name in (b"read",b"relay"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, 16-byte borrowed text span", report)
        self.source("""
dataclass Payload { tainted str text; list(int) xs }
noinline edit(copy Payload p) { p.xs.append(9); print(p.text,p.xs) }
run() {
    p = Payload(read_line(stdin),[1,2])
    edit(p)
    print(p.text,p.xs)
}
run()
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"abc [1, 2, 9]\nabc [1, 2]\n")
        self.assertNotIn(b"noinline edit, typed argument frame ABI",self.command("lower").stdout)

    def test_native_wide_text_call_headers_and_results(self):
        self.source("""
noinline widen(tainted str text) { return utf16(text) }
noinline narrow(tainted utf16 text) { return str(text) }
noinline inspect(tainted utf16 text) { print(text, text.len(), sep="|") }
consume() {
    line = read_line(stdin)
    wide = widen(line)
    inspect(wide)
    print(narrow(wide))
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline widen, typed argument frame ABI, whole-text result", report)
        self.assertIn(b"noinline narrow, typed argument frame ABI, whole-text result", report)
        self.assertIn(b"noinline inspect, typed argument frame ABI", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_transcode_native>", listing)
        self.assertTextHelper(b"<rt_move_whole_text>", listing)
        self.assertNotIn(b"<rt_transcode>", listing)
        self.assertNotIn(b"<rt_copy>", listing)
        self.assertEqual(self.command("run", stdin="hé𐐨\n".encode()).stdout,
                         "hé𐐨|4\nhé𐐨\n".encode())

    def test_native_wide_static_results_and_failure(self):
        self.source("""
noinline choose(bool flag) {
    if flag { return utf16("東京") }
    return utf16("𐐨")
}
noinline length(utf16 text) { return text.len() }
print(choose(false), length(choose(true)), sep="|")
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline choose, typed argument frame ABI, whole-text result (static)", report)
        self.assertIn(b"noinline length, typed argument frame ABI, borrowed text leaf", report)
        self.assertEqual(self.command("run").stdout, "𐐨|2\n".encode())
        self.source("""
noinline widen(tainted str text) heap(0) { return utf16(text) }
consume() {
    text = read_line(stdin)
    match widen(text) { err(e) => print(e) ok(x) => print(x) }
}
consume()
""")
        self.assertIn(b"noinline widen, typed argument frame ABI, whole-text result", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b"OutOfMemory\n")

    def test_native_text_index_frames(self):
        self.source("""
noinline byte_at(tainted str text, int i) { return text[i] }
noinline wide_at(tainted utf16 text, int i) { return text[i] }
noinline last(tainted utf16 text) { return text[-1] }
consume() {
    text = read_line(stdin)
    wide = utf16(text)
    print(byte_at(text,1), wide_at(wide,1), last(wide))
    saved = wide[1:]
    print(wide_at(saved,0), saved[-1], text[0], text[-1])
    match byte_at(text,-1) { panic(e) => print(e) ok(v) => print(v) }
    match wide_at(wide,4) { panic(e) => print(e) ok(v) => print(v) }
    match wide_at(wide[:0],0) { panic(e) => print(e) ok(v) => print(v) }
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline byte_at, typed argument frame ABI", report)
        self.assertIn(b"noinline wide_at, typed argument frame ABI", report)
        self.assertIn(b"noinline last, typed argument frame ABI", report)
        expected = b"195 233 56360\n233 56360 104 168\nOutOfBounds\nOutOfBounds\nOutOfBounds\n"
        for target in ("--target=v1", "--target=v2", "--target=v3", "--target=v4"):
            self.assertEqual(self.command("run", target, stdin="hé𐐨\n".encode()).stdout, expected)
        self.assertEqual(self.command("run", stdin="hé𐐨\n".encode()).stdout, expected)
        listing = self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span16>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)

    def test_native_text_index_literal_and_reversed(self):
        self.output("""
noinline at(int i) { return "abc"[i] }
noinline wide(int i) { return utf16("é𐐨")[i] }
noinline reversed_at(str value, int i) { return value.reversed()[i] }
print(at(1), wide(2), reversed_at("abc",1))
match at(3) { panic(e) => print(e) ok(v) => print(v) }
""", "98 56360 98\nOutOfBounds\n")

    def test_native_text_cursor_frames(self):
        self.source("""
noinline sum_bytes(tainted str text) {
    tainted wrap int total = 0
    for c in text { total += (tainted wrap int)c }
    return total
}
noinline sum_wide(tainted utf16 text) {
    tainted wrap int total = 0
    for c in text { total += (tainted wrap int)c }
    return total
}
consume() {
    text = read_line(stdin)
    wide = utf16(text)
    print(sum_bytes(text), sum_wide(wide), sum_bytes(text[1:]), sum_wide(wide[1:]))
    print(sum_bytes(text[:0]), sum_wide(wide[:0]))
}
consume()
""")
        report = self.command("lower", "--no-cache").stdout
        self.assertIn(b"sum_bytes, typed argument frame ABI", report)
        self.assertIn(b"sum_wide, typed argument frame ABI", report)
        sample = "hé𐐨"
        raw = sample.encode()
        wide = sample.encode("utf-16-le")
        units = [int.from_bytes(wide[i:i+2], "little") for i in range(0, len(wide), 2)]
        expected = f"{sum(raw)} {sum(units)} {sum(raw[1:])} {sum(units[1:])}\n0 0\n".encode()
        for target in ("--target=v1", "--target=v2", "--target=v3", "--target=v4"):
            self.assertEqual(self.command("run", target, stdin=raw+b"\n").stdout, expected)

    def test_literal_text_cursor_uses_one_span_under_unrolling(self):
        for lanes in (2,3,4,8):
            with self.subTest(lanes=lanes):
                self.output(f"""
unroll({lanes}) for c in "abc" {{ print(c) }}
unroll({lanes}) for c in utf16("é😀") {{ print(c) }}
""", "97\n98\n99\n233\n55357\n56832\n")

    def test_native_text_unit_edit(self):
        self.source("""
consume() {
    mutable(tainted str) text = read_line(stdin)
    text[1] = 90
    print(text)
    mutable(tainted utf16) wide = utf16(text)
    wide[-1] = 89
    print(wide)
}
consume()
""")
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b"aZc\naZY\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_set_unique_whole_text>", listing)
        self.assertIn(b"<rt_set_unique_whole_text16>", listing)
        self.assertNotIn(b"<rt_set_whole_text>", listing)
        self.assertNotIn(b"<rt_set_whole_text16>", listing)
        self.assertNotIn(b"<rt_text_set>", listing)
        self.assertNotIn(b"<rt_set16>", listing)

    def test_native_wide_case_result(self):
        self.source("""
noinline upper(tainted utf16 text) { return text.upper() }
consume() {
    line = read_line(stdin)
    wide = utf16(line)
    print(upper(wide))
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline upper, typed argument frame ABI, whole-text result", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_case_native16>", listing)
        self.assertNotIn(b"<rt_case>", listing)
        self.assertEqual(self.command("run", stdin="hé𐐨\n".encode()).stdout, "HÉ𐐀\n".encode())

    def test_native_text_header_list_index_uses_static_read_loan(self):
        self.source("""
noinline inspect(int index) {
    xs = ["aa","bbb","cccc"]
    print(xs[index],xs[-1])
    print(xs.len())
}
inspect(1)
""")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"bbb cccc\n3\n")
            asm = self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_new_static_header_list>",asm)
            self.assertIn(b"native text header cell with compile-time read loan",
                          self.command("lower",*flags).stdout)
            self.assertNotIn(b"<rt_get_header_list>",asm)
            self.assertNotIn(b"<rt_get>",asm)
        self.source("""
noinline consume(int index) {
    xs = [read_line(stdin),read_line(stdin)]
    print(xs[index])
    print(xs.len())
}
consume(1)
""")
        self.assertEqual(self.command("run",stdin=b"first\nlast\n").stdout,b"last\n2\n")
        asm = self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_new_header_list>",asm)
        self.assertNotIn(b"<rt_get_header_list>",asm)
        self.assertNotIn(b"<rt_get>",asm)
        self.assertNotIn(b"<rt_copy_whole_text>",asm)
        self.source("""
noinline inspect(int index) {
    xs = [read_line(stdin),read_line(stdin)]
    first = xs[index]
    second = first
    print(second,first.len())
    print(xs.len())
}
inspect(1)
""")
        self.assertEqual(self.command("run",stdin=b"one\ntwo\n").stdout,b"two 3\n2\n")
        asm = self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_new_header_list>",asm)
        for helper in (b"<rt_get>", b"<rt_copy>", b"<rt_copy_whole_text>"):
            self.assertNotIn(helper,asm)
        self.source("""
noinline measure(int n) {
    xs = [read_line(stdin),read_line(stdin),read_line(stdin),read_line(stdin)]
    tainted wrap int total=0
    for i in 1..n {
        first=xs[i & 3]
        second=first
        total+=(tainted wrap int)(second.len()+first.count("a"))
    }
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}
print(measure(4))
""")
        self.assertEqual(self.command("run",stdin=b"a\nbb\nccc\ndddd\n").stdout,b"15\n")
        asm = self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_new_header_list>",asm)
        self.assertNotIn(b"<rt_get>",asm)
        self.assertNotIn(b"<rt_copy>",asm)
        self.source("""
noinline inspect(int index) {
    xs = ["aa","bbb"]
    print(xs[index])
    print(xs.len())
}
inspect(2)
""")
        self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
        self.output("""
noinline independent(int index) {
    xs = ["first","last"]
    saved = copy(xs[index])
    xs[0] = "changed"
    print(saved,xs[0])
}
independent(0)
""", "first changed\n")

    def test_native_text_header_list_mutations_preserve_unique_cells(self):
        self.source("""
noinline static_change(int index) {
    xs = ["first","second","last"]
    xs[index] = "changed"
    xs.reverse()
    print(xs)
}
static_change(1)
noinline dynamic_change(int index) {
    xs = [read_line(stdin),read_line(stdin)]
    xs[index] = read_line(stdin).replace("a","z")
    xs.reverse()
    print(xs)
}
dynamic_change(0)
""")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"old\nother\naaa\n").stdout,
                             b"[last, changed, first]\n[other, zzz]\n")
            asm = self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_set_header_list>",b"<rt_reverse_unique_packed>"):
                self.assertIn(helper,asm)
            self.assertIn(b"native static text header cell store",self.command("lower",*flags).stdout)
            for helper in (b"<rt_set_static_header_list>",b"<rt_set>",b"<rt_reverse>",b"<rt_copy_whole_text>"):
                self.assertNotIn(helper,asm)
        self.source("""
noinline broken(int index) {
    xs = [read_line(stdin),read_line(stdin)]
    xs[index] = read_line(stdin)
    print(xs)
}
broken(2)
""")
        self.assertIn(b"OutOfBounds", self.command("run",stdin=b"a\nb\nc\n",status=1).stderr)

    def test_native_text_header_list_remove_and_pop_transfer_cells(self):
        self.source("""
noinline static_take(int index) {
    xs = ["first","second","last"]
    print(xs.remove(index))
    print(xs.pop())
    print(xs)
}
static_take(1)
noinline dynamic_take(int index) {
    xs = [read_line(stdin),read_line(stdin),read_line(stdin)]
    print(xs.remove(index))
    item=xs.pop()
    print(item)
    print(xs)
}
dynamic_take(1)
""")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"a\nb\nc\n").stdout,
                             b"second\nlast\n[first]\nb\nc\n[a]\n")
            asm = self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_remove_static_header_list>",b"<rt_pop_static_header_list>",
                           b"<rt_remove_header_list>",b"<rt_pop_header_list>"):
                self.assertIn(helper,asm)
            self.assertNotIn(b"<rt_remove>",asm)
            self.assertNotIn(b"<rt_pop>",asm)
        self.source("""
noinline broken(int index) {
    xs = ["a","b"]
    print(xs.remove(index))
    print(xs)
}
broken(3)
""")
        self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
        self.source("""
noinline consume(int index) {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[index]
    removed=xs.remove(index)
    print(before,removed,xs.len())
}
consume(0)
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\n").stdout,b"a a 1\n")

    def test_native_header_list_loan_across_removal_uses_static_owners(self):
        self.source("""
noinline choose(int index) {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    removed=xs.remove(index)
    print(removed.len(),before.len(),xs.len())
}
noinline selected() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    removed=xs.remove(0)
    print(removed.len())
    print(before)
}
choose(0)
choose(1)
selected()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"a\nbb\nccc\ndddd\neeeee\nffffff\n").stdout,
                             b"1 1 1\n4 3 1\n5\neeeee\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_new_header_list>",b"<rt_remove_header_list>",b"<rt_drop_header_list>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_get>",b"<rt_remove>",b"<rt_append>",b"<rt_copy>"):
                self.assertNotIn(helper,asm)
            self.assertRegex(self.command("layout",*flags).stdout,
                             rb"list\(str\).*native owner 16 bytes.*stride 8.*statically owned")

    def test_native_header_element_loan_survives_packet_mutation(self):
        self.source("""
noinline preserve() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    xs.append(read_line(stdin))
    xs.insert(0,read_line(stdin))
    xs[0]=read_line(stdin)
    _=xs.remove(0)
    xs.reverse()
    xs.sort()
    print(before)
}
preserve()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"aa\nb\nc\nd\ne\n").stdout,b"aa\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_push_header_list>",b"<rt_insert_header_list>",b"<rt_set_header_list>",
                           b"<rt_remove_header_list>",b"<rt_reverse_unique_packed>",b"<rt_sort_header_list>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_get>",b"<rt_append>",b"<rt_insert>",b"<rt_set>",b"<rt_remove>",b"<rt_sort>"):
                self.assertNotIn(helper,asm)

        self.source("""
noinline shifted() {
    xs=[read_line(stdin),read_line(stdin),read_line(stdin)]
    before=xs[2]
    _=xs.remove(0)
    removed=xs.remove(1)
    print(removed.len())
    print(before)
}
shifted()
""")
        self.assertEqual(self.command("run",stdin=b"a\nbb\nccc\n").stdout,b"3\nccc\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_remove_header_list>",asm)
        self.assertNotIn(b"<rt_get>",asm)
        self.assertNotIn(b"<rt_remove>",asm)

    def test_native_header_list_search_uses_typed_queries(self):
        self.source("""
noinline inspect(str q) {
    xs=["a","b","a",""]
    print(xs.count(q),q in xs,q not in xs)
}
noinline find(str q) {
    xs=["a","b","a",""]
    return xs.index(q)
}
noinline wide(utf16 q) {
    list(utf16) xs=["é","𐐨","é",""]
    print(xs.count(q),q in xs,q not in xs)
}
noinline wide_find(utf16 q) {
    list(utf16) xs=["é","𐐨","é",""]
    return xs.index(q)
}
inspect("a")
inspect("")
inspect("z")
print(find("a"),find("z") ?? -1)
wide(utf16("é"))
wide(utf16("𐐨"))
wide(utf16("z"))
print(wide_find(utf16("𐐨")),wide_find(utf16("z")) ?? -1)
""")
        expected = (b"2 true false\n1 true false\n0 false true\n0 -1\n"
                    b"2 true false\n1 true false\n0 false true\n1 -1\n")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm = self.command("build","--asm","--no-cache",*flags).stdout
            for operation in (b"find",b"count",b"contains"):
                for suffix in (b"",b"16"):
                    self.assertIn(b"<rt_"+operation+b"_header_list_span"+suffix+b">",asm)
            for helper in (b"<rt_find>",b"<rt_count>",b"<rt_compare>"):
                self.assertNotIn(helper,asm)

    def test_native_nested_scalar_list_updates_transfer_cells(self):
        self.source("""
noinline mutate(int idx) {
    xs=[[1,2],[3,4],[5]]
    xs[idx]=[7,8,9]
    xs.insert(1,[10,11])
    xs.reverse()
    print(xs.remove(2)[0],xs.pop().len(),xs[0][0],xs.len())
}
mutate(0)
mutate(1)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"10 3 5 2\n10 2 5 2\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for operation in (b"set",b"insert",b"remove",b"pop",b"reverse"):
                self.assertIn(b"<rt_"+operation+b"_nested_list>",asm)
                self.assertNotIn(b"<rt_"+operation+b">",asm)
            self.assertNotIn(b"<rt_get>",asm)
        for statement,index in (("xs[i]=[3]",2),("xs.insert(i,[3])",3),("print(xs.remove(i).len())",2)):
            self.source(f"""
noinline broken(int i) {{
    xs=[[1],[2]]
    {statement}
    print(xs.len())
}}
broken({index})
""")
            self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)

    def test_native_nested_scalar_list_explicit_clone_is_independent(self):
        self.source("""
noinline visit(int n) {
    mut xs=[[n,n+1],[n+2,n+3]]
    let ys=copy(xs)
    xs[0]=[n+10]
    print(sum(ys[0]),sum(xs[0]),ys[1][0])
}
visit(3)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"7 13 5\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_clone_nested_list>",asm)
            self.assertNotIn(b"<rt_clone>",asm)
            self.assertNotIn(b"<rt_copy_packed>",asm)

    def test_native_nested_scalar_list_independent_slice_and_print(self):
        for mutate,expected in (
            ("ys.reverse()",b"[[1, 2], [3, 4], [5, 6], [7, 8]] [[5, 6], [3, 4]]\n"),
            ("xs.reverse()",b"[[7, 8], [5, 6], [3, 4], [1, 2]] [[3, 4], [5, 6]]\n")):
            self.source(f"""
xs=[[1,2],[3,4],[5,6],[7,8]]
ys=xs[1:3]
{mutate}
print(xs,ys)
""")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                report=self.command("lower",*flags).stdout
                self.assertIn(b"independent native nested-list snapshot",report)
                self.assertEqual(report,self.command("lower","--no-cache",*flags).stdout)
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_snapshot_nested_list>",asm)
                self.assertIn(b"<rt_print_nested_i32>",asm)
                for generic in (b"<rt_view_words>",b"<rt_clone>",b"<rt_print_list>",b"<rt_drop>"):
                    self.assertNotIn(generic,asm)
        self.source("""
xs=[[1,2],[3,4],[5,6]]
ys=xs[1:]
print(ys,xs)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[[3, 4], [5, 6]] [[1, 2], [3, 4], [5, 6]]\n")
        self.assertNotIn(b"independent native nested-list snapshot",self.command("lower").stdout)
        self.source("""
noinline broken(int lo) {
    xs=[[1],[2]]
    ys=xs[lo:]
    ys.reverse()
    print(xs,ys)
}
broken(-1)
""")
        self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
        self.assertIn(b"independent native nested-list snapshot",self.command("lower").stdout)

    def test_native_nested_scalar_path_mutation(self):
        self.source("""
noinline mutate(int a,int b,int x) {
    xs=[[1,2],[3,4],[5,6],[7,8]]
    ys=xs[1:3]
    ys[a][b]=x
    ys[-1].append(x+1)
    print(xs,ys)
}
mutate(0,1,19)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            expected=b"[[1, 2], [3, 4], [5, 6], [7, 8]] [[3, 19], [5, 6, 20]]\n"
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for native in (b"<rt_snapshot_nested_list>",b"<rt_set_nested_scalar>",b"<rt_push_nested_scalar>"):
                self.assertIn(native,asm)
            for generic in (b"<rt_list_path>",b"<rt_view_words>",b"<rt_drop>"):
                self.assertNotIn(generic,asm)
        for type in ("bool","int8","uint8","int16","uint16","int","uint32","int64","uint64","float","double"):
            a,b,c,d,e,f = ("true","false","false","true","true","false") if type=="bool" else ("1","2","3","4","5","6")
            self.source(f"""
list(list({type})) xs=[[{a},{b}],[{c},{d}]]
{type} v={e}
xs[-1][0]=v
xs[0].append({f})
print(xs)
""")
            expected = (b"[[true, false, false], [true, true]]\n" if type=="bool" else
                b"[[1.0, 2.0, 6.0], [5.0, 4.0]]\n" if type in ("float","double") else
                b"[[1, 2, 6], [5, 4]]\n")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_set_nested_scalar>",asm)
                self.assertIn(b"<rt_push_nested_scalar>",asm)
                self.assertNotIn(b"<rt_list_path>",asm)
        self.source("""
list(list(float)) xs=[[1.5,2.0],[3.0]]
stream(xs[-1][-1],7.25)
print(xs)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[[1.5, 2.0], [7.25]]\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_stream_nested_scalar>",asm)
        self.assertIn(b"movnti",asm)
        self.assertIn(b"sfence",asm)
        self.assertNotIn(b"<rt_list_path>",asm)
        for path in ("xs[-3][0]=4","xs[0][-3]=4","xs[2].append(4)"):
            self.source(f"""
xs=[[1,2],[3]]
{path}
print(xs)
""")
            self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
            self.assertNotIn(b"<rt_list_path>",self.command("build","--asm").stdout)

    def test_native_nested_scalar_self_extension(self):
        self.source("""
noinline extend_at(int i) {
    xs=[[1,2],[3,4]]
    xs[i].extend(xs[i])
    xs[-1].extend(xs[-1])
    print(xs)
}
extend_at(0)
extend_at(1)
""")
        expected=b"[[1, 2, 1, 2], [3, 4, 3, 4]]\n[[1, 2], [3, 4, 3, 4, 3, 4, 3, 4]]\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_extend_nested_scalar_cell>",asm)
            self.assertNotIn(b"<rt_list_path>",asm)
            self.assertNotIn(b"<rt_extend>",asm)
        self.source("""
noinline extend_other(int i, int j) {
    xs=[[1,2],[3,4]]
    xs[i].extend(xs[j])
    print(xs)
}
extend_other(0,1)
extend_other(1,1)
""")
        self.assertEqual(self.command("run").stdout,b"[[1, 2, 3, 4], [3, 4]]\n[[1, 2], [3, 4, 3, 4]]\n")
        asm=self.command("build","--asm").stdout
        self.assertIn(b"<rt_extend_nested_scalar_cell>",asm)
        self.assertNotIn(b"<rt_list_path>",asm)
        self.assertNotIn(b"<rt_extend>",asm)

        self.source("""
noinline mixed(int i) {
    xs=[[1,2],[3,4]]
    xs[i].extend(xs[-1])
    xs[-1].extend(xs[i])
    print(xs)
}
mixed(0)
mixed(1)
""")
        expected=(b"[[1, 2, 3, 4], [3, 4, 1, 2, 3, 4]]\n"
                  b"[[1, 2], [3, 4, 3, 4, 3, 4, 3, 4]]\n")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_extend_nested_scalar_cell>",asm)
            self.assertNotIn(b"<rt_list_path>",asm)

    def test_native_nested_scalar_disjoint_extension(self):
        for ty, values, expected in (
            *((ty, "1,2,3,4", "[[1, 2, 3, 4], [3, 4, 1, 2, 3, 4]]")
              for ty in ("int8","uint8","int16","uint16","int","uint32","int64","uint64")),
            *((ty, "1.25,2.5,3.75,4.5", "[[1.25, 2.5, 3.75, 4.5], [3.75, 4.5, 1.25, 2.5, 3.75, 4.5]]")
              for ty in ("float","double")),
            ("bool", "true,false,true,true", "[[true, false, true, true], [true, true, true, false, true, true]]"),
        ):
            a,b,c,d=values.split(",")
            self.source(f"""
list(list({ty})) xs=[[{a},{b}],[{c},{d}]]
first=0
second=1
xs[first].extend(xs[second])
xs[-1].extend(xs[-2])
print(xs)
""")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,(expected+"\n").encode())
                self.assertEqual(self.command("run",*flags).stdout,(expected+"\n").encode())
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_extend_nested_scalar_cell>",asm)
                self.assertNotIn(b"<rt_list_path>",asm)
                self.assertNotIn(b"<rt_extend>",asm)
        self.source("""
list(list(int)) xs=[[],[3,4]]
xs[1].extend(xs[0])
xs[0].extend(xs[1])
print(xs)
""")
        self.assertEqual(self.command("run").stdout,b"[[3, 4], [3, 4]]\n")
        self.assertIn(b"<rt_extend_nested_scalar_cell>",self.command("build","--asm").stdout)
        for expr in ("xs[2].extend(xs[0])", "xs[0].extend(xs[2])", "xs[-3].extend(xs[-1])"):
            self.source("xs=[[1,2],[3,4]]\n"+expr+"\nprint(xs)\n")
            self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
            self.assertNotIn(b"<rt_list_path>",self.command("build","--asm").stdout)

    def test_native_nested_scalar_extension_between_closed_owners(self):
        source="""
noinline extend_between(int i,int j) {
    xs=[[1,2],[3,4]]
    ys=[[5,6],[7,8]]
    zs=[[9],[10]]
    xs[i].extend(ys[j])
    zs[1].extend(xs[i])
    print(xs,ys,zs)
}
extend_between(0,1)
extend_between(1,0)
"""
        expected=(b"[[1, 2, 7, 8], [3, 4]] [[5, 6], [7, 8]] [[9], [10, 1, 2, 7, 8]]\n"
                  b"[[1, 2], [3, 4, 5, 6]] [[5, 6], [7, 8]] [[9], [10, 3, 4, 5, 6]]\n")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_extend_nested_scalar_cell>",asm)
            self.assertNotIn(b"<rt_list_path>",asm)
        # If one home escapes to an unplanned ABI, both extensions in
        # the dependent layout component must stay on the old path.
        self.source("noinline opaque(list(list(int)) xs) { print(xs) }\n"+
                    source.replace("xs[i].extend(ys[j])","opaque(ys); xs[i].extend(ys[j])"))
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_extend_nested_scalar_cell>",asm)
        self.assertEqual(self.command("run").stdout,b"[[5, 6], [7, 8]]\n"+expected.splitlines(keepends=True)[0]+
                         b"[[5, 6], [7, 8]]\n"+expected.splitlines(keepends=True)[1])

    def test_native_nested_child_independent_snapshot(self):
        self.source("""
a = [[1,2], [3,4], [5,6], [7,8]]
b = a[:]
c = b[0][:]
b[-1][0] = -7
b[0].extend(b[0])
c[1] = 17
print(a, b, c)
""")
        expected=b"[[1, 2], [3, 4], [5, 6], [7, 8]] [[1, 2, 1, 2], [3, 4], [5, 6], [-7, 8]] [1, 17]\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            cold=self.command("lower","--no-cache",*flags).stdout
            self.assertEqual(cold,self.command("lower",*flags).stdout)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for native in (b"<rt_snapshot_nested_list>",b"<rt_snapshot_unique_span>",b"<rt_extend_nested_scalar_cell>",
                           b"<rt_set_nested_scalar>",b"<rt_print_nested_i32>"):
                self.assertIn(native,asm)
            for generic in (b"<rt_view_words>",b"<rt_list_path>",b"<rt_drop>",b"<rt_clone>",b"<rt_print_list>"):
                self.assertNotIn(generic,asm)
        for type in ("bool","int8","uint8","int16","uint16","int","uint32","int64","uint64","float","double"):
            a,b,c,d,e=("true","false","false","true","true") if type=="bool" else ("1","2","3","4","5")
            self.source(f"""
list(list({type})) xs=[[{a},{b}],[{c},{d}]]
ys=xs[0][:]
ys[1]={e}
xs[0].extend(xs[0])
print(xs,ys)
""")
            expected=(b"[[true, false, true, false], [false, true]] [true, true]\n" if type=="bool" else
                      b"[[1.0, 2.0, 1.0, 2.0], [3.0, 4.0]] [1.0, 5.0]\n" if type in ("float","double") else
                      b"[[1, 2, 1, 2], [3, 4]] [1, 5]\n")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_snapshot_unique_span>",asm)
                self.assertNotIn(b"<rt_view_words>",asm)
                self.assertNotIn(b"<rt_list_path>",asm)
        self.source("""
xs=[[1,2],[3,4]]
ys=xs[0][:]
print(ys,xs)
""")
        self.assertEqual(self.command("run").stdout,b"[1, 2] [[1, 2], [3, 4]]\n")
        self.assertNotIn(b"<rt_snapshot_unique_span>",self.command("build","--asm").stdout)

    def test_native_streaming_scalar_snapshots_and_record_fields(self):
        for type in ("int","uint32","int64","uint64","float","double"):
            self.source(f"""
list({type}) xs=[1,2,3,4]
ys=xs[1:3]
stream(ys[0],99)
stream(xs[-1],42)
print(xs,ys)
""")
            expect=(b"[1.0, 2.0, 3.0, 42.0] [99.0, 3.0]\n" if type in ("float","double") else
                    b"[1, 2, 3, 42] [99, 3]\n")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,expect)
                self.assertEqual(self.command("run",*flags).stdout,expect)
                report=self.command("lower",*flags).stdout
                self.assertIn(b"movnti, sfence, statically unique owner",report)
                self.assertEqual(report,self.command("lower","--no-cache",*flags).stdout)
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                for native in (b"<rt_snapshot_unique_span>",b"movnti",b"sfence"):
                    self.assertIn(native,asm)
                for generic in (b"<rt_view_words>",b"<rt_stream_bits>",b"<rt_stream>",b"<rt_drop>"):
                    self.assertNotIn(generic,asm)
        self.source("""
struct Box { list(int) data }
struct Pair { Box left; Box right }
xs = [0,1,2,3,4,5,6]
ys = xs[:]
pair = Pair(Box(xs[1:5]), Box(copy(ys)))
stream(pair.left.data[2], 19)
stream(pair.right.data[-1], 21)
stream(ys[0], 42)
stream(ys[1], ys[0])
print(xs, ys, pair.left.data, pair.right.data)
""")
        expect=b"[0, 1, 2, 3, 4, 5, 6] [42, 42, 2, 3, 4, 5, 6] [1, 2, 19, 4] [0, 1, 2, 3, 4, 5, 21]\n"
        self.assertEqual(self.command("run","--no-cache").stdout,expect)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",asm)
        self.assertNotIn(b"<rt_view_words>",asm)
        self.assertNotIn(b"<rt_stream_bits>",asm)
        self.assertNotIn(b"<rt_drop>",asm)

    def test_native_contiguous_nested_list_borrows(self):
        for type in ("bool","int8","uint8","int16","uint16","int","uint32","int64","uint64","float","double"):
            a,b,c,d=("true","false","false","true") if type=="bool" else ("1","2","3","4")
            self.source(f"""
list(list({type})) xs=[[{a},{b}],[{c},{d}]]
ys=xs[1:]
print(ys,xs)
""")
            expect=(b"[[false, true]] [[true, false], [false, true]]\n" if type=="bool" else
                    b"[[3.0, 4.0]] [[1.0, 2.0], [3.0, 4.0]]\n" if type in ("float","double") else
                    b"[[3, 4]] [[1, 2], [3, 4]]\n")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,expect)
                report=self.command("lower",*flags).stdout
                self.assertIn(b"native contiguous nested-list borrow",report)
                self.assertEqual(report,self.command("lower","--no-cache",*flags).stdout)
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_borrow_nested_list>",asm)
                for generic in (b"<rt_view_words>",b"<rt_snapshot_nested_list>",b"<rt_drop>",b"<rt_print_list>"):
                    self.assertNotIn(generic,asm)
        for code, expect in (("""
xs=[[1,2],[3,4],[5,6]]
ys=xs[1:]
print(sum(ys[0]),ys,xs)
""",b"7 [[3, 4], [5, 6]] [[1, 2], [3, 4], [5, 6]]\n"),("""
xs=[[1,2],[3,4]]
ys=xs[1:]
print(ys)
xs.reverse()
print(xs)
""",b"[[3, 4]]\n[[3, 4], [1, 2]]\n"),("""
list(list(int)) xs=[]
ys=xs[:]
print(ys,xs)
""",b"[] []\n")):
            self.source(code)
            self.assertEqual(self.command("run","--no-cache").stdout,expect)
            self.assertNotIn(b"<rt_view_words>",self.command("build","--asm").stdout)
            self.assertIn(b"native contiguous nested-list borrow",self.command("lower").stdout)
        self.source("""
noinline broken(int lo) {
    xs=[[1],[2]]
    ys=xs[lo:]
    print(ys,xs)
}
broken(-1)
""")
        self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
        self.assertIn(b"native contiguous nested-list borrow",self.command("lower").stdout)

    def test_native_nested_child_readonly_borrow_and_snapshot(self):
        for type in ("bool","int8","uint8","int16","uint16","int","uint32","int64","uint64","float","double"):
            a,b,c,d,e=("true","false","true","false","true") if type=="bool" else ("1","2","3","4","5")
            self.source(f"""
list(list({type})) xs=[[{a},{b},{c}],[{d},{e}]]
ys=xs[0][1:]
print(ys,xs)
""")
            expect=(b"[false, true] [[true, false, true], [false, true]]\n" if type=="bool" else
                    b"[2.0, 3.0] [[1.0, 2.0, 3.0], [4.0, 5.0]]\n" if type in ("float","double") else
                    b"[2, 3] [[1, 2, 3], [4, 5]]\n")
            for target in ("v1","v3"):
                flags=("--target="+target,)
                self.assertEqual(self.command("run","--no-cache",*flags).stdout,expect)
                self.assertEqual(self.command("run",*flags).stdout,expect)
                report=self.command("lower",*flags).stdout
                self.assertIn(b"statically selected borrowed scalar snapshot",report)
                self.assertEqual(report,self.command("lower","--no-cache",*flags).stdout)
                asm=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_view_borrowed_words>",asm)
                for generic in (b"<rt_snapshot_unique_span>",b"<rt_view_words>",b"<rt_drop>"):
                    self.assertNotIn(generic,asm)
        self.source("""
xs=[[1,2],[3,4]]
ys=xs[0][:]
xs[0].extend(xs[0])
print(ys,xs)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[1, 2] [[1, 2, 1, 2], [3, 4]]\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",asm)
        self.assertNotIn(b"<rt_view_words>",asm)
        self.source("""
xs=[[1,2],[3,4]]
ys=xs[0][:]
print(ys)
xs[0].extend(xs[0])
print(xs)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"[1, 2]\n[[1, 2, 1, 2], [3, 4]]\n")
        self.assertNotIn(b"<rt_snapshot_unique_span>",self.command("build","--asm","--no-cache").stdout)
        self.assertIn(b"statically selected borrowed scalar snapshot",self.command("lower").stdout)

    def test_native_nested_chained_borrow_and_copy(self):
        self.source("""
xs=[[1,2],[3,4],[5,6],[7,8]]
ys=xs[1:]
zs=ys[1:2]
cs=zs[0][1:]
print(cs,zs,ys,xs)
""")
        expected=b"[6] [[5, 6]] [[3, 4], [5, 6], [7, 8]] [[1, 2], [3, 4], [5, 6], [7, 8]]\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for native in (b"<rt_borrow_nested_list>",b"<rt_borrow_nested_span>",b"<rt_view_borrowed_words>"):
                self.assertIn(native,asm)
            for generic in (b"<rt_view_words>",b"<rt_snapshot_nested_list>",b"<rt_snapshot_unique_span>",b"<rt_drop>"):
                self.assertNotIn(generic,asm)
        self.source("""
xs=[[1,2],[3,4],[5,6],[7,8]]
ys=xs[1:]
zs=ys[1:2]
zs[0][0]=99
cs=copy(ys)
xs.reverse()
print(zs,cs,xs)
""")
        expected=b"[[99, 6]] [[3, 4], [5, 6], [7, 8]] [[7, 8], [5, 6], [3, 4], [1, 2]]\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run","--no-cache",*flags).stdout,expected)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for native in (b"<rt_borrow_nested_list>",b"<rt_snapshot_nested_span>",b"<rt_clone_nested_span>"):
                self.assertIn(native,asm)
            self.assertNotIn(b"<rt_view_words>",asm)
            self.assertNotIn(b"<rt_drop>",asm)
        self.source("""
noinline broken(int lo) {
    xs=[[1],[2],[3]]
    ys=xs[1:]
    zs=ys[lo:]
    print(zs,ys,xs)
}
broken(-1)
""")
        self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)
        self.assertIn(b"<rt_borrow_nested_span>",self.command("build","--asm").stdout)

    def test_native_nested_scalar_list_named_child_moves(self):
        self.source("""
noinline named(int i) {
    first=[i,i+1]
    renamed=first
    print(renamed[0])
    second=[i+2,i+3]
    xs=[renamed,second]
    add=[i+4,i+5]
    xs.insert(1,add)
    replacement=[i+6,i+7]
    xs[2]=replacement
    print(xs[0][1],xs[1][0],xs[2][1])
}
named(3)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"3\n4 7 10\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_new_nested_list>",b"<rt_push_nested_list>",b"<rt_insert_nested_list>",
                           b"<rt_set_nested_list>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_append>",b"<rt_get>",b"<rt_copy_packed>",b"<rt_move_packed>"):
                self.assertNotIn(helper,asm)
        self.source("""
noinline aliased(int i) {
    first=[i,i+1]
    xs=[first,[i+2]]
    print(first[0],xs[0][1])
}
aliased(3)
""")
        self.assertEqual(self.command("run").stdout,b"3 4\n")
        # A live non-transferring source cannot claim a unique child move.
        self.assertNotIn(b"<rt_push_nested_list>",self.command("build","--asm","--no-cache").stdout)

    def test_native_nested_scalar_list_borrow_and_last_use_transfer(self):
        self.source("""
noinline measure(int i,int j) {
    xs=[[1,2],[3,4,5]]
    print(xs.len(),xs[i].len(),xs[i][j])
}
noinline empty() {
    list(list(int)) xs=[[],[6]]
    print(xs[0].len(),xs[-1][0])
}
measure(0,1)
measure(1,2)
empty()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"2 2 2\n2 3 5\n0 6\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_new_nested_list>",b"<rt_push_nested_list>",b"<rt_release_nested_list_frame>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_append>",b"<rt_get>",b"<rt_new_packed>",b"<rt_move_packed>"):
                self.assertNotIn(helper,asm)
            lower=self.command("lower",*flags).stdout
            self.assertIn(b"borrow native nested scalar-list span",lower)
            self.assertIn(b"take last-use native nested scalar-list owner",lower)
            layout=self.command("layout",*flags).stdout
            self.assertRegex(layout,rb"list\(list\(int\)\).*native owner 16 bytes.*stride 16.*statically owned")
        self.source("""
noinline flags(int i) { list(list(bool)) xs=[[true,false],[false,true]]; print(xs[i][0]) }
noinline numbers(int i) { list(list(int64)) xs=[[4294967296,4294967297],[-4294967296,-4294967297]]; print(xs[i][1]) }
noinline real(int i) { list(list(double)) xs=[[1.5,2.5],[3.25,4.5]]; print(xs[i][0]) }
flags(0)
flags(1)
numbers(0)
numbers(1)
real(1)
""")
        self.assertEqual(self.command("run").stdout,b"true\nfalse\n4294967297\n-4294967297\n3.25\n")
        self.assertNotIn(b"<rt_get>",self.command("build","--asm","--no-cache").stdout)
        for outer,inner in ((2,0),(1,3)):
            self.source(f"""
noinline broken(int i,int j) {{
    xs=[[1,2],[3,4,5]]
    print(xs[i][j])
}}
broken({outer},{inner})
""")
            self.assertIn(b"OutOfBounds",self.command("run",status=1).stderr)

    def test_native_header_list_insert_moves_only_unique_cells(self):
        self.source("""
noinline insert_static(int index) {
    xs=["a","c"]
    xs.insert(index,"b")
    print(xs)
}
noinline insert_owned(int index) {
    xs=[read_line(stdin),read_line(stdin)]
    xs.insert(index,read_line(stdin))
    print(xs)
}
insert_static(1)
insert_static(0)
insert_static(2)
insert_owned(1)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"a\nc\nb\n").stdout,
                             b"[a, b, c]\n[b, a, c]\n[a, c, b]\n[a, b, c]\n")
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_insert_header_list>",asm)
            self.assertIn(b"<rt_insert_static_header_list>",asm)
            self.assertNotIn(b"<rt_insert>",asm)
        self.source("""
noinline invalid(int index) {
    xs=[read_line(stdin),read_line(stdin)]
    xs.insert(index,read_line(stdin))
    print(xs)
}
invalid(4)
""")
        self.assertIn(b"OutOfBounds",self.command("run",stdin=b"a\nc\nb\n",status=1).stderr)

    def test_native_header_list_sort_preserves_owners(self):
        self.source("""
noinline static_sort() {
    xs=["b","ab","","a","b"]
    xs.sort()
    print(xs)
    xs.sort(reverse=true)
    print(xs)
}
noinline owned_sort() {
    xs=[read_line(stdin),read_line(stdin),read_line(stdin)]
    xs.sort()
    print(xs)
}
noinline wide_sort() {
    list(utf16) xs=["Ā","ÿ","A","","Ā"]
    xs.sort()
    print(xs)
}
static_sort()
owned_sort()
wide_sort()
""")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            output=self.command("run",*flags,stdin=b"z\naa\na\n").stdout.decode()
            self.assertEqual(output,'[, a, ab, b, b]\n[b, b, ab, a, ]\n[a, aa, z]\n[, A, ÿ, Ā, Ā]\n')
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_sort_header_list>",asm)
            self.assertIn(b"<rt_sort_header_list16>",asm)
            self.assertNotIn(b"<rt_sort_text>",asm)
            self.assertNotIn(b"<rt_sort_wide>",asm)
        self.source("""
noinline snapshot() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    xs.sort()
    print(before,xs[0])
}
snapshot()
""")
        self.assertEqual(self.command("run",stdin=b"z\na\n").stdout,b"z a\n")

    def test_legacy_aggregate_replacement_reads_typed_spans(self):
        source=r"""
struct Bytes { str text; str query; str replacement }
struct Wide { utf16 text; utf16 query; utf16 replacement }
noinline change(Bytes b) {
    return Bytes(b.text.replace(b.query,b.replacement),b.query,b.replacement)
}
noinline change_wide(Wide b) {
    return Wide(b.text.replace(b.query,b.replacement),b.query,b.replacement)
}
print(change(Bytes("ababa","ab","x")).text)
print(change(Bytes("a\0b\0","\0","!")).text)
print(change_wide(Wide("a𐐨b𐐨","𐐨","é")).text)
match change(Bytes("old","","x")) { err(e) => print(e) ok(v) => print(v.text) }
"""
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.source(source)
            expected="xxa\na!b!\naébé\nEmptySeparator\n".encode()
            self.assertEqual(self.command("run",*flags).stdout,expected)
            self.assertEqual(self.command("lower",*flags).stdout.count(b"flat native scalar/unique-text product result"),4)
            listing = self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_unique_replace_whole",listing)
            self.assertIn(b"<rt_unique_replace_whole16>",listing)
            self.assertNotIn(b"<rt_store_replaced_spans",listing)
            self.source(source+"""
n=read_int(stdin)
print(change(Bytes("12 12",str(n),"x")).text)
print(change_wide(Wide("12 12",utf16(str(n)),"x")).text)
""")
            self.assertEqual(self.command("run",*flags,stdin=b"12\n").stdout,expected+b"x x\nx x\n")
            self.assertNotIn(b"flat native scalar/unique-text product result",self.command("lower",*flags).stdout)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_store_replaced_spans",listing)
            self.assertIn(b"<rt_store_replaced_spans16>",listing)
            for legacy in (b"<rt_replace>",b"<rt_replace16>",b"<rt_replace_auto>",b"<rt_replace_target>"):
                self.assertNotIn(legacy,listing)

    def test_replacement_input_and_result_storage_are_independent(self):
        self.source("""
struct Input { str text; str query; str replacement }
noinline show(Input input) {
    result = input.text.replace(input.query,input.replacement)
    print(result,result.count(input.replacement))
}
show(Input("ababa","ab","x"))
""")
        for target in ("v1","v3"):
            flags = ("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"xxa 2\n")
            report = self.command("lower",*flags).stdout
            self.assertIn(b"replace into native whole-text header",report)
            listing = self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_unique_replace_whole",listing)
            self.assertIn(b"<rt_count_whole",listing)
            self.assertNotIn(b"<rt_unique_replace_spans",listing)
            self.assertNotIn(b"<rt_store_replaced_spans",listing)
            self.assertNotIn(b"<rt_drop_whole_text>",listing)
        self.source("""
struct Input { str text; str query; str replacement }
noinline pack(str text) { return Input(text.replace("a","b"),"a","b") }
print(pack("aaa").text)
""")
        self.assertIn(b"noinline pack, typed argument frame ABI, flat native scalar/unique-text product result",
                      self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout,b"bbb\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_replace_whole",listing)
        self.assertIn(b"<rt_move_unique_whole_text>",listing)
        for legacy in (b"<rt_store_replaced_spans",b"<rt_result>",b"<rt_copy_whole_text>",
                       b"<rt_drop_whole_text>",b"<rt_move_whole_text>"):
            self.assertNotIn(legacy,listing)

    def test_native_replacement_whole_results_and_failure(self):
        self.source("""
noinline replace3(tainted str text, str query, str replacement) {
    return text.replace(query,replacement)
}
consume() {
    line = read_line(stdin)
    print(replace3(line,"aa","x"), replace3(line,"aa",""))
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline replace3, typed argument frame ABI, whole-text result", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_replace_whole", listing)
        self.assertNotIn(b"<rt_replace>", listing)
        self.assertEqual(self.command("run", stdin=b"aaaaa\n").stdout, b"xxa a\n")
        self.source("""
consume() {
    mut input = read_line(stdin)
    match input = input.replace("","x") {
        err(e) => print(e,input)
        ok(_) => print(input)
    }
}
consume()
""")
        self.assertEqual(self.command("run", stdin=b"old\n").stdout, b"EmptySeparator old\n")
        self.source("""
noinline change(str text) heap(0) { return text.replace("a","aa") }
match change("a") { err(e) => print(e) ok(v) => print(v) }
""")
        self.assertTextHelper(b"<rt_replace_whole", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\n")


    def test_unique_replacement_result_transfer(self):
        self.source("""
noinline change(str text, str query, str replacement) {
    return text.replace(query,replacement)
}
noinline relay(str text) { return change(text,"aa","x") }
print(relay("aaaaa"))
""")
        for target in ("--target=v1", "--target=v3"):
            self.assertEqual(self.command("run",target).stdout,b"xxa\n")
            report = self.command("lower",target).stdout
            self.assertGreaterEqual(report.count(b"statically unique result owner"),2)
            listing = self.command("build","--asm","--no-cache",target).stdout
            self.assertIn(b"<rt_unique_replace_whole",listing)
            for helper in (b"<rt_replace_whole", b"<rt_copy_whole_text>", b"<rt_drop_whole_text>"):
                self.assertNotIn(helper,listing)

    def test_native_replacement_utf16_span_arguments_and_alias(self):
        self.source("""
noinline apply(tainted utf16 text, tainted utf16 query, tainted utf16 replacement) {
    return text.replace(query,replacement)
}
consume() {
    line = read_line(stdin)
    text = utf16(line)
    query = text[1:3]
    replacement = text[3:4]
    result = apply(text,query,replacement)
    print(result,text,sep="|")
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_replace_spans16>", listing)
        self.assertNotIn(b"<rt_replace16>", listing)
        self.assertEqual(self.command("run", stdin="a𐐨b𐐨\n".encode()).stdout,
                         "abbb|a𐐨b𐐨\n".encode())

    def test_native_trim_python_whitespace_and_raw_boundaries_without_heap(self):
        self.source("""
noinline wide(utf16 text) heap(0) { print(text.strip()) }
noinline narrow(utf8 text) heap(0) { print(text.strip()) }
noinline raw(str text) heap(0) { print(text.strip()) }
noinline ascii_only(ascii text) heap(0) { print(text.strip()) }
wide(utf16("\\u{1c}\\u{a0}𐐨\\u{200b}\\u{3000}\\u{1f}"))
narrow(utf8("\\u{1c}\\u{a0}𐐨\\u{200b}\\u{3000}\\u{1f}"))
raw(" \\u{1c}\\u{a0}𐐨\\u{200b}\\u{3000}\\u{1f} ")
ascii_only(ascii(" \\u{1c}x\\u{1f} "))
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"<rt_trim_native16>", b"<rt_trim_native8>", b"<rt_trim_native_byte>"):
            self.assertIn(helper, listing)
        self.assertNotIn(b"<rt_strip>", listing)
        self.assertEqual(self.command("run").stdout,
                         "𐐨\u200b\n𐐨\u200b\n\x1c\u00a0𐐨\u200b\u3000\x1f\n\x1cx\x1f\n".encode())

    def test_multiple_live_text_owners_use_one_borrowed_span(self):
        source = """
noinline join(str a,str b) { return a+b }
noinline measure(str a,str b,bool flag) {
    left = join(a,b)
    right = join(b,a)
    view = left[1:]
    if flag { view = right[2:] }
    return view.len() + left.len() + right.len()
}
print(measure("abc","defg",false),measure("abc","defg",true))
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"20 19\n")
        self.assertEqual(self.command("run", "--no-cache").stdout, b"20 19\n")
        lower = self.command("lower").stdout
        self.assertEqual(lower.count(b"16-byte borrowed text subview"), 2)
        self.assertEqual(lower.count(b"statically unique result owner"), 2)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>", listing)
        self.assertIn(b"<rt_unique_concat_whole>", listing)
        self.assertIn(b"<rt_drop_unique_whole_text>", listing)
        self.assertNotIn(b"<rt_view_text_owned_whole>", listing)
        self.assertNotIn(b"<rt_drop_slice>", listing)
        self.assertNotIn(b"<rt_concat_whole>", listing)
        self.source(source.replace("left[1:]", "left.strip()").replace("right[2:]", "right.strip()")
                    .replace('"abc","defg"', '" a","b "'))
        self.assertEqual(self.command("run").stdout, b"10 12\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_trim_native_byte>", listing)
        self.assertNotIn(b"<rt_keep_trimmed_whole>", listing)
        self.assertNotIn(b"<rt_drop_slice>", listing)
        escaped = source.replace("return view.len() + left.len() + right.len()", "return view")
        (self.work / "main").unlink(missing_ok=True)
        self.reject(escaped, "a string view cannot escape its local owner")
        self.source(escaped.replace("return view", "return copy(view)"))
        self.assertEqual(self.command("run").stdout, b"bcdefg fgabc\n")
        listing = self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)
        self.assertNotIn(b"<rt_move_view_text_owned_whole>",listing)

    def test_branch_selected_borrow_releases_unselected_owner_before_copy(self):
        self.source("""noinline join(str a,str b) {return a+b}
noinline choose(str a,str b,bool flag) heap(2KiB) {
    left=join(a,b)
    right=join(b,a)
    view=left[1:]
    if flag {view=right[2:]}
    return copy(view)
}
a="a"*400
b="b"*400
print(choose(a,b,false).len(),choose(a,b,true).len())
""")
        self.assertEqual(self.command("run").stdout,b"799 798\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>",listing)
        self.assertIn(b"<rt_unique_clone_native_text>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)

    def test_native_trim_borrowed_and_explicit_sets(self):
        self.source("""
noinline cut(tainted str line) {
    wide = utf16(line)
    return copy(wide.strip())
}
noinline show(tainted utf16 text) { print(text, text.len(), sep="|") }
consume() {
    line = read_line(stdin)
    text = utf16(line)
    show(text.strip())
    saved = cut(line)
    show(saved.strip(utf16("xy")))
    show(saved)
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_trim_native16>", listing)
        self.assertIn(b"<rt_trim_set_native16>", listing)
        self.assertNotIn(b"<rt_keep_trimmed_whole>", listing)
        self.assertNotIn(b"<rt_drop_slice>", listing)
        self.assertTextHelper(b"<rt_clone_native_text16>", listing)
        self.assertNotIn(b"<rt_strip16>", listing)
        self.assertEqual(self.command("run", stdin="　x𐐨y \n".encode()).stdout,
                         "x𐐨y|4\n𐐨|2\nx𐐨y|4\n".encode())

    def test_native_trim_keeps_snapshot_and_default_byte_rules(self):
        self.source("""
noinline consume(str a, str b) {
    let line = a+b
    let initial = utf8(line)
    mut growable(utf8) text = initial
    let saved = copy(text.strip())
    text += "!"
    print(saved, text, sep="|")
    print(str(text).strip())
}
consume(" ","hé ")
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_trim_native8>", listing)
        self.assertIn(b"<rt_unique_extend_whole>", listing)
        self.assertNotIn(b"<rt_keep_trimmed_whole>", listing)
        self.assertNotIn(b"<rt_drop_slice>", listing)
        self.assertTextHelper(b"<rt_clone_native_text>", listing)
        self.assertEqual(self.command("run").stdout,
                         "hé| hé !\n hé !\n".encode())

    def test_borrowed_window_keeps_one_owner_across_loop(self):
        self.source("""noinline decorate(str text) {return "["+text+"]"}
consume() {
    n=read_int(stdin)
    text="x"+str(n)+"y"
    window=text[1:3]
    wrap int total=0
    for i in 1..10 {total+=(wrap int)decorate(window).len()}
    print(total & 2147483647)
}
consume()
""")
        self.assertEqual(self.command("run",stdin=b"42\n").stdout,b"40\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)

    def test_independent_subviews_use_separate_owner_generations(self):
        source = """noinline inspect(str a,str b) {
    mut growable(str) text=a+b
    let left=text[1:]
    let n=left.len()
    text+="!"
    let right=text[2:]
    print(n,right)
}
inspect("ab","cd")
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"3 cd!\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_extend_whole>",listing)
        self.assertIn(b"<rt_view_text_span>",listing)
        self.assertNotIn(b"<rt_view_text_owned_whole>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)
        (self.work / "main").unlink(missing_ok=True)
        self.reject(source.replace("print(n,right)","print(n,left,right)"),"cannot be used after its source")

    def test_native_validation_keeps_alias_and_case_layout(self):
        self.source("""
noinline inspect(tainted str text) {
    valid = utf8(text)
    print(valid.upper(), valid.len(), sep="|")
}
consume() {
    line = read_line(stdin)
    wide = utf8(line)
    first = wide[1:]
    inspect(str(first))
    print(wide)
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_validate_span", listing)
        self.assertNotIn(b"<rt_validate>", listing)
        self.assertTextHelper(b"<rt_case_native8>", listing)
        self.assertEqual(self.command("run", stdin="xhé𐐨\n".encode()).stdout, "HÉ𐐀|7\nxhé𐐨\n".encode())

    def test_validation_uses_typed_spans_even_for_legacy_aggregate_fields(self):
        self.source(r"""
struct Bag { str text }
noinline inspect(Bag value) { valid=utf8(value.text); return valid.len() }
noinline consume(Bag b,Bag c) {
    valid=utf8(b.text)
    match valid=utf8(c.text) { err(e)=>print(e,valid) ok(_)=>print(valid) }
}
noinline as_ascii(Bag b) { return ascii(b.text).len() }
consume(Bag("old"),Bag("\xff"))
consume(Bag("old"),Bag("hé"))
print(inspect(Bag("hé")),as_ascii(Bag("abc")))
match as_ascii(Bag("hé")) { err(e)=>print(e) ok(v)=>print(v) }
""")
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,
                             "InvalidEncoding old\nhé\n3 3\nInvalidEncoding\n".encode())
            listing=self.command("build","--asm","--no-cache","--target="+target).stdout
            self.assertIn(b"<rt_validate_span",listing)
            for legacy in (b"<rt_validate>",b"<rt_validate_auto>",b"<rt_validate_target>"):
                self.assertNotIn(legacy,listing)

    def test_native_validation_failure_preserves_prior_value(self):
        self.source("""
consume() {
    mut text = utf8(read_line(stdin))
    match text = utf8(read_line(stdin)) {
        err(e) => print(e, text)
        ok(_) => print(text)
    }
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_validate_span", listing)
        self.assertEqual(self.command("run", stdin=b"old\n\xff\n").stdout, b"InvalidEncoding old\n")
        self.assertEqual(self.command("run", stdin=b"old\nnew\n").stdout, b"new\n")

    def test_native_case_encoding_and_subview(self):
        self.source("""
noinline upper(utf8 text) { return text.upper() }
noinline lower(utf16 text) { return text.lower() }
noinline raw(str text) { return text.upper() }
noinline convert(str a, str b) {
    text = a + b
    wide = utf16(text)
    narrow = utf8(wide)
    print(upper(narrow), lower(wide[1:]), raw(text), sep="|")
}
convert("xΟΣß", "𐐨")
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"<rt_case_native8>", b"<rt_case_native16>", b"<rt_case_native_byte>"):
            self.assertTextHelper(helper, listing)
        self.assertNotIn(b"<rt_case>", listing)
        self.assertEqual(self.command("run").stdout, "XΟΣSS𐐀|οσß𐐨|XΟΣß𐐨\n".encode())
        self.source("""
noinline upper(utf16 text) heap(0) { return text.upper() }
noinline run(bool flag) {
    mut utf16 value = "ß"
    if flag { value = "𐐨" }
    match upper(value) { err(e) => print(e) ok(v) => print(v) }
    print(value)
}
run(false)
run(true)
""")
        self.assertEqual(self.command("run").stdout, "OutOfMemory\nß\nOutOfMemory\n𐐨\n".encode())

    def test_native_wide_join_and_growth(self):
        self.source("""
consume() {
    text = read_line(stdin)
    wide = utf16(text)
    suffix = utf16("𐐨")
    joined = wide + suffix + wide
    print(joined, joined.len(), sep="|")
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_join_whole16>", listing)
        self.assertNotIn(b"<rt_text_join>", listing)
        self.assertNotIn(b"<rt_copy_whole_text>", listing)
        self.assertNotIn(b"<rt_drop_whole_text>", listing)
        self.assertEqual(self.command("run", stdin="hé\n".encode()).stdout,
                         "hé𐐨hé|6\n".encode())
        self.source("""
noinline grow(bool choose) {
    mut str base = "é"
    if choose { base = "東京" }
    let initial = utf16(base)
    mut growable(utf16) text = initial
    let saved = copy(text)
    text += initial
    print(saved, text, text.len(), sep="|")
}
grow(false)
grow(true)
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_unique_extend_self16>", listing)
        self.assertNotIn(b"<rt_extend16>", listing)
        self.assertNotIn(b"<rt_copy_whole_text>", listing)
        self.assertNotIn(b"<rt_drop_whole_text>", listing)
        self.assertEqual(self.command("run").stdout, "é|éé|2\n東京|東京東京|4\n".encode())

    def test_unique_self_extension_last_alias_and_allocation_failure(self):
        self.source("""
noinline grow(str a,str b) heap(128) {
    initial=a+b
    text=initial
    text+=initial
    return text.len()
}
match grow("abcdefghijklmnopqrstuvwxyzabcdefghijklmno","abcdefghijklmnopqrstuvwxyzabcdefghijklmno") {
    ok(n)=>print(n)
    err(e)=>print(e)
}
print(grow("ab","cd"))
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\n8\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_extend_self>",listing)
        self.assertNotIn(b"<rt_unique_extend_whole>",listing)
        self.assertNotIn(b"<rt_copy_whole_text>",listing)
        self.assertNotIn(b"<rt_drop_whole_text>",listing)

    def test_native_wide_transcoding_and_whole_header_copies(self):
        self.source("""
noinline display() {
    line = read_line(stdin)
    wide = utf16(line)
    copy = wide
    narrow = str(wide)
    print(wide, copy.len(), narrow, sep="|")
}
display()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_transcode_native>", listing)
        self.assertIn(b"<rt_print_native16>", listing)
        self.assertNotIn(b"<rt_transcode>", listing)
        self.assertNotIn(b"<rt_print16>", listing)
        self.assertNotIn(b"<rt_copy>", listing)
        self.assertEqual(self.command("run", stdin="hé𐐨\n".encode()).stdout,
                         "hé𐐨|4|hé𐐨\n".encode())
        large = "𐐨" * 80 + "é"
        self.assertEqual(self.command("run", stdin=(large + "\n").encode()).stdout,
                         f"{large}|161|{large}\n".encode())
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"|0|\n")

    def test_native_wide_static_choices_and_roundtrip_parse(self):
        self.source("""
noinline choose(bool flag) {
    mut utf16 text = "東京"
    if flag { text = "𐐨" }
    let saved = text
    print(text.len(), saved, sep="|")
}
choose(false)
choose(true)
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_print_native16>", listing)
        self.assertNotIn(b"<rt_text16>", listing)
        self.assertNotIn(b"<rt_copy>", listing)
        self.assertEqual(self.command("run").stdout, "2|東京\n2|𐐨\n".encode())
        self.source("""
consume() {
    line = read_line(stdin)
    wide = utf16(line)
    print(int.parse(str(wide)))
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_transcode_native>", listing)
        self.assertIn(b"<rt_parse_whole_int>", listing)
        self.assertEqual(self.command("run", stdin=b"12345\n").stdout, b"12345\n")

    def test_native_wide_transcode_invalid_input_and_generic_consumer(self):
        self.source("""
noinline consume() {
    line = read_line(stdin)
    wide = utf16(line)
    print(wide)
}
match consume() { err(e) => print(e) ok(_) => print("ok") }
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_transcode_native>", listing)
        self.assertEqual(self.command("run", stdin=b"\xff\n").stdout, b"InvalidEncoding\n")
        self.source("""
noinline consume() {
    line = read_line(stdin)
    wide = utf16(line)
    print(wide.lines().len())
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_transcode_native>", listing)
        self.assertIn(b"<rt_lines_unique_view_list_header16>", listing)
        self.assertNotIn(b"<rt_transcode>", listing)
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"1\n")
        self.source("""
noinline consume() {
    line = read_line(stdin)
    wide = utf16(line)
    print(wide.lines())
}
consume()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_transcode>", listing)
        self.assertNoTextHelper(b"<rt_transcode_native>", listing)
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"[1]\n")

    def test_native_interpolation_packet_mixed_scalars_and_borrowed_text(self):
        self.source("""
noinline render(int n, double x, tainted str name, bool flag) {
    return f"{name}={n}, {x} {flag}"
}
consume() {
    text = read_line(stdin)
    print(render(-42,1.25,text[1:4],true))
    print(render(5,-2.5,text,false))
}
consume()
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline render, typed argument frame ABI, whole-text result", report)
        self.assertIn(b"16-byte borrowed text span", report)
        self.assertIn(b"interpolate using native scalar and byte-span packet", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_unique_format_native_parts>", listing)
        self.assertNotIn(b"<rt_format_native_parts>", listing)
        self.assertNotIn(b"<rt_format_parts>", listing)
        self.assertEqual(self.command("run", stdin=b"xabcx\n").stdout,
                         b"abc=-42, 1.25 true\nxabcx=5, -2.5 false\n")

    def test_unique_interpolation_with_multiple_borrowed_owners(self):
        self.source("""
noinline choose(bool flag,int n) {
    a = f"left-{n}"
    b = f"right-{n+1}"
    view = a[1:]
    if flag { view = b[1:] }
    return view.len()+a.len()+b.len()
}
print(choose(false,42),choose(true,42))
""")
        self.assertEqual(self.command("run").stdout, b"21 22\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_unique_format_native_parts_plain>", listing)
        self.assertIn(b"<rt_drop_unique_whole_text>", listing)
        self.assertIn(b"<rt_view_text_span>", listing)
        for legacy in (b"<rt_format_native_parts_plain>", b"<rt_drop_whole_text>",
                       b"<rt_view_text_owned_whole>", b"<rt_drop_slice>"):
            self.assertNotIn(legacy, listing)

    def test_native_interpolation_heap_limit_and_fixed_fallback(self):
        self.source("""
noinline escape(int n) heap(0) { return f"n={n}" }
match escape(42) { err(e) => print(e) ok(x) => print(x) }
""")
        self.assertIn(b"interpolate using native scalar and byte-span packet", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"OutOfMemory\n")
        self.source("""
display(int n) heap(0) { print(f"n={n}") }
display(42)
""")
        self.assertIn(b"interpolate using native packet and fixed stack buffer", self.command("lower").stdout)
        self.assertIn(b"<rt_format_native_fixed_plain>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout, b"n=42\n")

    def test_scalar_formatting_uses_native_text_header_and_result(self):
        self.source("""
noinline render(int64 x) { return str(x) }
noinline format_all(int64 n, uint64 u, double f, bool b) {
    print(str(n),str(u),str(f),str(b))
    print("[" + str(n) + "]")
    print(render(n))
}
format_all(-9223372036854775808,18446744073709551615,1.25,true)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline render, typed argument frame ABI, whole-text result", report)
        self.assertEqual(report.count(b"scalar formatting into native whole-text header"), 6)
        listing = self.command("build", "--asm", "--no-cache").stdout
        for name in (b"integer", b"float", b"flag"):
            self.assertTextHelper(b"<rt_format_whole_" + name + b">", listing)
        self.assertNotIn(b"<rt_format_plain>", listing)
        self.assertEqual(self.command("run").stdout,
            b"-9223372036854775808 18446744073709551615 1.25 true\n[-9223372036854775808]\n-9223372036854775808\n")

    def test_scalar_formatting_generic_consumer_keeps_scalar_and_result(self):
        self.source("""
run(int n) { print(str(n)[1:4],n) }
run(12345)
""")
        self.assertTextHelper(b"<rt_format_whole_integer>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout, b"234 12345\n")

    def test_whole_text_leaf_borrows_native_argument_packet(self):
        self.source("""
noinline measure(str text, int n) { return text.len() + n }
noinline count_a(str text) { return text.count("a") }
print(measure("abc", 7), measure("", 11), count_a("banana"), count_a(""))
""")
        report = self.command("lower").stdout
        for name in (b"measure", b"count_a"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, borrowed text leaf", report)
        self.assertEqual(self.command("run").stdout, b"10 11 3 0\n")
        self.source("""
noinline measure(tainted str text, int n) { return text.len() + n }
run() {
    text = read_line(stdin)
    print(measure(text, 3), measure(text[:], 3))
}
run()
""")
        self.assertNotIn(b"noinline measure, typed argument frame ABI, borrowed text leaf", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abcdef\n").stdout, b'9 9\n')

    def test_typed_mixed_argument_packet_contiguous_homes(self):
        calls = "\n".join("    n = measure(n, text)" for _ in range(20))
        self.source(f"""
noinline measure(int n, str text) {{ return n + text.len() }}
noinline relay(int n, str text) {{
{calls}
    return n
}}
print(relay(5,"abc"), relay(12,""))
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        body = listing.split(b"relay:\n", 1)[1].split(b"\nmeasure:", 1)[0]
        self.assertGreaterEqual(body.count(b"lea rdx, [rbx+"), 18)
        self.assertEqual(self.command("run").stdout, b"65 12\n")

    def test_whole_text_argument_header_when_other_use_requires_descriptor(self):
        self.source("""
noinline size(tainted str text) { return text.len() }
run() {
    text = read_line(stdin)
    upper = text.upper()
    print(upper, size(text))
}
run()
""")
        self.assertIn(b"noinline size, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"hello\n").stdout, b"HELLO 5\n")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b" 0\n")

    def test_scalar_reductions_in_legacy_aggregate_homes_use_native_packet(self):
        self.source("""
struct Bag { list(int8) xs; list(wrap int8) ys; list(double) zs }
noinline amount(Bag b) { return sum(b.xs) }
noinline wrapsum(Bag b) { return sum(b.ys) }
noinline real(Bag b) { return sum(b.zs) }
noinline work(int8 n) {
    b=Bag([n,10],[(wrap int8)n,(wrap int8)10],[1.25,-2.5])
    match amount(b) { ok(v)=>print(v) panic(e)=>print(e) }
    print(wrapsum(b),real(b))
}
work(4)
work(120)
""")
        expected=b"14\n14 -1.25\nIntegerOverflow\n-126 -1.25\n"
        for target in ("v1","v2","v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run","--target="+target).stdout,expected)
                listing=self.command("build","--target="+target,"--asm","--no-cache").stdout
                wrapping=b"rt_wrap_packed8" if target=="v3" else b"rt_narrow_packed8"
                for helper in (b"rt_sum_packed_i8",b"rt_sum_packed_f64",wrapping):
                    self.assertIn(b"<"+helper+b">",listing)
                for helper in (b"rt_sum_i8",b"rt_sum_f64",b"rt_wrap8",b"rt_narrow8"):
                    self.assertNotIn(b"<"+helper+b">",listing)

    def test_whole_text_argument_branch_provenance(self):
        source = """
noinline count_text(tainted str text) { return text.len() }
run() {
    initial = read_line(stdin)
    text = "pre" + initial
    if initial.len() > 3 { text = initial }
    print(count_text(text))
}
run()
"""
        self.source(source)
        self.assertIn(b"noinline count_text, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b"6\n")
        self.assertEqual(self.command("run", stdin=b"abcdef\n").stdout, b"6\n")
        self.reject(source.replace("text = initial }", "text = initial[1:4] }"), "string views are immutable")
        self.source(source.replace("text = initial }", "text = copy(initial[1:4]) }"))
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b"6\n")
        self.assertEqual(self.command("run", stdin=b"abcdef\n").stdout, b"3\n")

    def test_whole_text_predicate_arguments(self):
        source = """
noinline inspect(tainted str text, str query) {
    print(text == query, text.startswith(query), text.endswith("a"), text.count(query))
    print(query in text, text.index(query) ?? -1, text.len())
}
run() { inspect(read_line(stdin), "ab") }
run()
"""
        self.source(source)
        self.assertIn(b"noinline inspect, typed argument frame ABI", self.command("lower").stdout)
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"compare", b"affix", b"count", b"contains", b"find"):
            self.assertIn(b"<rt_" + helper + b"_whole", listing)
        for text, expected in (
            (b"ababa\n", b"false true true 2\ntrue 0 5\n"),
            (b"ab\n", b"true true false 1\ntrue 0 2\n"),
            (b"\n", b"false false false 0\nfalse -1 0\n"),
        ):
            self.assertEqual(self.command("run", stdin=text).stdout, expected)
        self.source(source.replace('inspect(read_line(stdin), "ab")',
                                   'text = read_line(stdin)\n    inspect(text[1:3], "ab")'))
        self.assertIn(b"noinline inspect, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"aabb\n").stdout, b"true true false 1\ntrue 0 2\n")

    def test_whole_text_argument_predicate_with_local_input(self):
        self.source("""
noinline inspect(str query) {
    text = read_line(stdin)
    print(text.startswith(query), query in text, text.count(query), text.len())
}
inspect("ab")
""")
        self.assertIn(b"noinline inspect, typed argument frame ABI", self.command("lower").stdout)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_input_whole", listing)
        self.assertEqual(self.command("run", stdin=b"abcab\n").stdout, b"true true 2 5\n")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"false false 0 0\n")

    def test_whole_text_predicates_mixed_descriptor_fallback(self):
        self.source("""
noinline inspect(tainted str text) {
    view = text[1:3]
    print(text.startswith(view), text.count("a"), view.len())
}
inspect(read_line(stdin))
""")
        self.assertIn(b"noinline inspect, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"aaaa\n").stdout, b"true 4 2\n")

    def test_whole_text_forwarding_across_call_graph(self):
        source = """
noinline parse_number(tainted str text) { return int.parse(text) }
noinline relay(tainted str text, tainted bool select) {
    saved = text
    if select { saved = "7" }
    return parse_number(saved)
}
noinline first(tainted str text, tainted bool select) { return relay(text, select) }
run() {
    text = read_line(stdin)
    select = text.len() > 2
    print(first(text, select), relay(text, false))
}
run()
"""
        self.source(source)
        report = self.command("lower").stdout
        for name in (b"parse_number", b"relay", b"first"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI", report)
        self.assertEqual(self.command("run", stdin=b"12\n").stdout, b"12 12\n")
        self.assertEqual(self.command("run", stdin=b"123\n").stdout, b"7 123\n")
        self.source(source.replace("relay(text, false)", "relay(text[1:], false)"))
        report = self.command("lower").stdout
        for name in (b"parse_number", b"relay", b"first"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI", report)
        self.assertEqual(self.command("run", stdin=b"123\n").stdout, b"7 23\n")

    def test_whole_text_forwarding_dependency_preserves_independent_calls(self):
        self.source("""
noinline from_text(tainted str text) { return int.parse(text) }
noinline from_literal(str text) { return int.parse(text) }
noinline relay(tainted str text) { return from_text(text) + from_literal("5") }
run() {
    text = read_line(stdin)
    print(relay(text[1:]))
}
run()
""")
        report = self.command("lower").stdout
        for name in (b"from_text", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI", report)
        self.assertIn(b"noinline from_literal, typed argument frame ABI", report)
        self.assertEqual(self.command("run", stdin=b"123\n").stdout, b"28\n")

    def test_whole_text_forwarding_mixed_owned_alias_fallback(self):
        self.source("""
noinline parse_number(tainted str text) { return int.parse(text) }
noinline relay(tainted str text) {
    saved = text
    saved = read_line(stdin)
    return parse_number(saved)
}
run() { print(relay(read_line(stdin))) }
run()
""")
        report = self.command("lower").stdout
        self.assertNotIn(b"noinline relay, typed argument frame ABI", report)
        self.assertEqual(self.command("run", stdin=b"12\n7\n").stdout, b"7\n")

    def test_whole_text_forwarding_rejects_owned_escape(self):
        source="""
noinline echo(str text) { return text }
noinline outer(str text) { return echo(text).len() }
print(outer("abc"))
"""
        self.source(source)
        report=self.command("lower").stdout
        self.assertIn(b"noinline echo, typed argument frame ABI",report)
        self.assertIn(b"whole-text result (static)",report)
        self.assertIn(b"noinline outer, typed argument frame ABI, register scalar result",report)
        self.assertEqual(self.command("run").stdout,b"3\n")
        self.source(source+"""
n=read_int(stdin)
print(outer(str(n)))
""")
        report=self.command("lower").stdout
        self.assertNotIn(b"noinline echo, typed argument frame ABI",report)
        self.assertNotIn(b"noinline outer, typed argument frame ABI",report)
        self.assertEqual(self.command("run",stdin=b"12345\n").stdout,b"3\n5\n")

    def test_whole_text_argument_join_and_growing_aliases(self):
        self.source("""
noinline render(str prefix, str suffix, str middle) {
    text = prefix + middle + suffix
    saved = copy(text)
    text += text + ":" + suffix
    print(text, saved, text.startswith(prefix), sep="|")
}
render("ab", "cd", "-")
render("", "", "")
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline render, typed argument frame ABI", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_join_whole", listing)
        self.assertEqual(self.command("run").stdout, b"ab-cdab-cd:cd|ab-cd|true\n:||true\n")

    def test_whole_text_growing_join_self_alias_and_budget(self):
        source = """
noinline grow(str a, str b) {
    text = a + b
    saved = copy(text)
    text = text + text + ":" + b
    print(text, saved, sep="|")
}
match grow("ab","cd") { err(e) => print(e) }
"""
        self.source(source)
        self.assertIn(b"noinline grow, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"abcdabcd:cd|abcd\n")
        self.source(source.replace("grow(str a, str b) {", "grow(str a, str b) heap(32) {"))
        self.assertIn(b"noinline grow, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"OutOfMemory\n")

    def test_whole_text_argument_join_limits(self):
        self.source("""
noinline render(str a, str b, str c) heap(0) {
    text = a + b + c
    print(text)
}
match render("a","b","c") { err(e) => print(e) }
""")
        self.assertIn(b"noinline render, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"OutOfMemory\n")

    def test_whole_text_join_result_provenance(self):
        self.source("""
noinline size(tainted str text) { return text.len() }
run() {
    text = read_line(stdin)
    joined = text + "!" + text
    print(size(joined), joined)
}
run()
""")
        self.assertIn(b"noinline size, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"ab\n").stdout, b"5 ab!ab\n")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"1 !\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_move_unique_whole_text>",listing)
        self.assertNotIn(b"<rt_copy_whole_text>",listing)
        self.assertNotIn(b"<rt_drop_whole_text>",listing)
        image=(self.work/"main").read_bytes()
        self.command("build")
        self.assertEqual(image,(self.work/"main").read_bytes())
        self.command("build","--no-cache","-j1")
        self.assertEqual(image,(self.work/"main").read_bytes())

    def test_whole_text_join_many_parts(self):
        parts = ' + ":" + '.join(["text"] * 60)
        self.source(f"""
noinline join(str text) {{
    result = {parts}
    print(result.len(), result.startswith(text), result.endswith(text))
}}
join("ab")
join("")
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                self.assertIn(b"noinline join, typed argument frame ABI", self.command("lower", target).stdout)
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertTextHelper(b"<rt_join_whole", listing)
        self.assertEqual(self.command("run").stdout, b"179 true true\n59 true true\n")

    def test_whole_text_join_from_noncontiguous_views(self):
        self.source("""
noinline size(tainted str text) { return text.len() }
run() {
    text = read_line(stdin)
    view = text[:]
    joined = view + "!" + view
    print(joined, size(joined))
}
run()
""")
        self.assertIn(b"noinline size, typed argument frame ABI", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abcdef\n").stdout, b'abcdef!abcdef 13\n')
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"! 1\n")

    def test_whole_text_owned_result_forwarding(self):
        self.source("""
noinline line() { return read_line(stdin) }
noinline relay() { return line() }
noinline parse_number(tainted str text) { return int.parse(text) }
run() {
    text = relay()
    print(text, text.len(), parse_number(text))
}
run()
""")
        report = self.command("lower").stdout
        for name in (b"line", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, whole-text result", report)
        self.assertIn(b"noinline parse_number, typed argument frame ABI", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_move_whole_text>", listing)
        self.assertEqual(self.command("run", stdin=b"42\n").stdout, b"42 2 42\n")

    def test_whole_text_owned_result_explicit_copy(self):
        self.source("""
noinline make(str a, str b) { return a + ":" + b }
noinline relay(str a, str b) { return make(a, b) }
run() {
    ebx int keep = 23
    text = relay("ab", "cd")
    saved = copy(text)
    text += "!"
    print(text, saved, text.len(), keep, sep="|")
}
run()
""")
        report = self.command("lower").stdout
        for name in (b"make", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, whole-text result", report)
        self.command("build", "--no-cache")
        fresh = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), fresh)
        self.assertEqual(self.command("run").stdout, b"ab:cd!|ab:cd|6|23\n")

    def test_explicit_text_slice_copy_result_forwarding(self):
        self.source("""
noinline cut(str a, str b, int hi) {
    text = a+b
    return copy(text[1:hi])
}
noinline relay(str a, str b, int hi) { return cut(a,b,hi) }
noinline inspect(str value) { print(value,value.len(),value.count("b")) }
run(int n) {
    saved = relay("abc","def",n)
    inspect(saved)
    print(saved)
    inspect(cut("bbb","abc",4))
}
run(5)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline relay, typed argument frame ABI, whole-text result", report)
        self.assertIn(b"noinline cut, typed argument frame ABI, whole-text result", report)
        self.assertIn(b"noinline inspect, typed argument frame ABI", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_clone_native_text>", listing)
        self.assertNotIn(b"<rt_view_words>", listing)
        self.assertEqual(self.command("run").stdout, b"bcde 4 1\nbcde\nbba 3 2\n")

    def test_explicit_text_slice_copy_absence_preserves_previous_result(self):
        self.source("""
noinline line() {
    text = read_line(stdin)
    return copy(text[1:4])
}
run() {
    text = line()
    match text = line() { ok(_) => print(text) none => print(text) }
}
run()
""")
        self.assertIn(b"noinline line, typed argument frame ABI, whole-text result", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abcde\n").stdout, b"bcd\n")
        self.assertEqual(self.command("run", stdin=b"abcde\nfghij\n").stdout, b"ghi\n")
        self.assertEqual(self.command("run", stdin=b"abcde\n\n").stdout, b"\n")
        self.source("""
noinline cut(str a,str b) {
    text = a+b
    return copy(text[1:4])
}
print(cut("abc","def").lines().len())
print(cut("xyz","abc"))
""")
        self.assertNotIn(b"owned-text slice result", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"1\nyza\n")

    def test_whole_text_owned_result_absence_keeps_previous_owner(self):
        self.source("""
noinline line() { return read_line(stdin) }
run() {
    text = line()
    match text = line() { ok(_) => print(text) none => print(text) }
}
run()
""")
        self.assertIn(b"noinline line, typed argument frame ABI, whole-text result", self.command("lower").stdout)
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b"abc\n")
        self.assertEqual(self.command("run", stdin=b"abc\ndef\n").stdout, b"def\n")
        self.assertEqual(self.command("run", stdin=b"abc\n\n").stdout, b"\n")

    def test_whole_text_scalar_format_result_keeps_existing_argument_abi(self):
        self.source("""
noinline message(str text, int n) {
    print(text.len())
    return "x" + str(n)
}
print(message("abc", 7))
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline message, typed argument frame ABI", report)
        self.assertIn(b"noinline message, typed argument frame ABI, whole-text result", report)
        self.assertEqual(self.command("run").stdout, b"3\nx7\n")

    def test_whole_text_result_fallback_propagates_to_all_callers(self):
        self.source("""
noinline make(str a, str b) { return a + ":" + b }
noinline relay(str a, str b) { return make(a, b) }
print(relay("ab", "cd").lines().len())
print(make("x", "y"))
""")
        report = self.command("lower").stdout
        self.assertNotIn(b", whole-text result", report)
        self.assertEqual(self.command("run").stdout, b"1\nx:y\n")

    def test_whole_text_static_result_forwarding(self):
        self.source("""
noinline choose(bool first) {
    if first { return "alpha" }
    return "beta"
}
noinline relay(bool first) { return choose(first) }
run() {
    text = relay(true)
    saved = text
    text = relay(false)
    print(saved, text, text.len(), sep="|")
}
run()
""")
        report = self.command("lower").stdout
        for name in (b"choose", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, whole-text result (static)", report)
        self.assertEqual(self.command("run").stdout, b"alpha|beta|4\n")

    def test_whole_text_static_result_proves_every_argument_origin(self):
        source="""
noinline str choose(str a,str b,bool first) { if first {return a}; return b }
noinline utf16 pick(utf16 a,utf16 b,bool first) { if first {return a}; return b }
let x=choose("alpha","beta",false)
let y=choose("gamma","delta",true)
print(x,y)
print(pick("α","β",false),pick("é","𐐨",true))
"""
        expected="beta gamma\nβ é\n".encode()
        for target in ("v1","v2","v3","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"whole-text result (static)"),4)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for legacy in (b"rt_copy",b"rt_move",b"rt_drop",b"rt_result",b"rt_copy_whole_text"):
                self.assertNotIn(b"<"+legacy+b">",asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
            self.source(source+"""
let n=read_int(stdin)
print(choose("literal",str(n),false),pick("β",utf16(str(n)),false))
""")
            self.assertEqual(self.command("run",*flags,stdin=b"123\n").stdout,expected+b"123 123\n")
            self.assertNotIn(b"whole-text result (static)",self.command("lower",*flags).stdout)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline str choose(str a,str b,bool first) { if first {return a}; return b }
let a="alpha"
mut x=choose(a,"beta",true)
x[0]=90
print(a,x)
""")
        self.assertEqual(self.command("run").stdout,b"alpha Zlpha\n")
        self.assertNotIn(b"whole-text result (static)",self.command("lower").stdout)

    def test_whole_text_static_result_grounded_through_direct_calls(self):
        source="""
noinline str leaf(str msg) {return msg}
noinline str relay1(str msg) {return leaf(msg)}
noinline str relay2(str msg) {return relay1(msg)}
print(relay2("alpha"),relay1("beta"),leaf("gamma"))
"""
        for target in ("v1","v2","v3","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,b"alpha beta gamma\n")
            self.assertEqual(self.command("lower",*flags).stdout.count(b"whole-text result (static)"),5)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for legacy in (b"rt_copy",b"rt_drop",b"rt_move",b"rt_result"):
                self.assertNotIn(b"<"+legacy+b">",asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
            self.source(source+"""
let n=read_int(stdin)
print(relay1(str(n)))
""")
            self.assertEqual(self.command("run",*flags,stdin=b"123\n").stdout,b"alpha beta gamma\n123\n")
            self.assertNotIn(b"whole-text result (static)",self.command("lower",*flags).stdout)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline str leaf(str msg) {return msg}
noinline str other(str msg) {return msg}
noinline str relay(str msg) {return leaf(msg)}
let n=read_int(stdin)
let fn(str)->str f=leaf if n>0 else other
print(relay("alpha"),f(str(n)))
""")
        self.assertEqual(self.command("run",stdin=b"2\n").stdout,b"alpha 2\n")
        self.assertEqual(self.command("run",stdin=b"-2\n").stdout,b"alpha -2\n")
        self.assertNotIn(b"whole-text result (static)",self.command("lower").stdout)
        self.source("""
noinline str tail(str msg,int n) {if n<1 {return msg}; become tail(msg,n-1)}
print(tail("alpha",3))
""")
        self.assertEqual(self.command("run").stdout,b"alpha\n")
        self.assertNotIn(b"whole-text result (static)",self.command("lower").stdout)

    def test_whole_text_static_result_consumed_by_owned_result(self):
        self.source("""
noinline label() { return "tag" }
noinline make(str suffix) { return label() + ":" + suffix }
text = make("x")
print(text, text.len())
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline label, typed argument frame ABI, whole-text result (static)", report)
        self.assertIn(b"noinline make, typed argument frame ABI, whole-text result", report)
        self.assertEqual(self.command("run").stdout, b"tag:x 5\n")

    def test_whole_text_result_mixed_owned_and_static_fallback(self):
        self.source("""
noinline choose(bool known, str text) {
    if known { return "literal" }
    return text + "!"
}
print(choose(true, "abc"), choose(false, "abc"))
""")
        self.assertNotIn(b", whole-text result", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"literal abc!\n")

    def test_borrowed_packed_list_arguments_mixed_packet(self):
        self.source("""
noinline measure(list(int) xs, str tag, int n) {
    print(xs.len(), xs.sum(), xs[n], tag, xs.count(2), 2 in xs)
}
run(int n) {
    xs = [n,n+1,n+2]
    measure(xs, "ok", 1)
    print(xs)
}
run(1)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments", report)
        self.assertIn(b"typed contiguous scalar list count", report)
        self.assertEqual(self.command("run").stdout, b"3 6 2 ok 1 true\n[1, 2, 3]\n")

    def test_borrowed_packed_list_arguments_empty_and_multiple(self):
        self.source("""
noinline inspect(list(int) xs, list(bool) flags, str tag) {
    print(xs.len(), xs.sum(), xs.count(2), flags.count(true), tag)
}
run(int n) {
    list(int) xs = []
    flags = [true,false,true]
    inspect(xs, flags, "empty")
    xs.append(n)
    inspect(xs, flags, "one")
}
run(2)
""")
        self.assertIn(b"noinline inspect, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"0 0 0 2 empty\n1 2 1 2 one\n")

    def test_borrowed_packed_list_argument_iteration_and_view_strides(self):
        source = """
noinline scan(list(int) values) {
    int64 total = 0
    for value in values { total += (int64)value }
    return total
}
run(int n) {
    values = [i for i in 1..n]
    print(scan(values), values.len())
}
run(5)
"""
        self.source(source)
        self.assertIn(b"noinline scan, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"15 5\n")
        self.source(source.replace("scan(values)", "scan(values[1:4])"))
        self.assertIn(b"noinline scan, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"9 5\n")
        self.source(source.replace("scan(values)", "scan(values[:])"))
        report = self.command("lower").stdout
        self.assertIn(b"noinline scan, typed argument frame ABI, packed list arguments", report)
        self.assertNotIn(b"packed dynamic length/stride", report)
        self.assertEqual(self.command("run").stdout, b'15 5\n')
        self.source(source.replace("scan(values)", "scan(values[-2:])"))
        self.assertIn(b"noinline scan, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"9 5\n")

    def test_borrowed_packed_list_forwarding_across_mixed_calls(self):
        source = """
noinline scan(list(int) values, str tag) {
    print(tag, end=":")
    return values.sum()
}
noinline relay(list(int) values, str tag) {
    saved = values
    return scan(saved,tag) + 1
}
run(int n) {
    values = [n,n+1,n+2]
    print(relay(values,"ok"),values.len())
}
run(2)
"""
        self.source(source)
        report = self.command("lower").stdout
        for name in (b"scan", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        self.assertEqual(self.command("run").stdout, b"ok:10 3\n")
        self.source(source.replace('relay(values,"ok")', 'relay(values[:],"ok")'))
        report = self.command("lower").stdout
        for name in (b"scan", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        self.assertEqual(self.command("run").stdout, b'ok:10 3\n')

    def test_borrowed_contiguous_span_mixed_whole_and_slices(self):
        self.source("""
noinline scan(list(int) values, int needle) {
    print(values, values.len(), values.count(needle), values.sum())
}
noinline relay(list(int) values, int needle) {
    saved = values
    scan(saved,needle)
}
run(int n) {
    values = [n,n+1,n+2,n+3,n+4]
    window = values[1:4]
    relay(values,n+2)
    relay(window,n+2)
    relay(window[1:2],n+2)
    relay(values[2:2],n+2)
    values[2] = 99
    relay(window,n+2)
}
run(1)
""")
        report = self.command("lower").stdout
        for name in (b"scan", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        self.assertEqual(self.command("run").stdout,
                         b"[1, 2, 3, 4, 5] 5 1 15\n[2, 3, 4] 3 1 9\n[3] 1 1 3\n[] 0 0 0\n[2, 3, 4] 3 1 9\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>", listing)
        self.assertIn(b"<rt_view_borrowed_words>", listing)
        for name in (b"rt_view_packed", b"rt_move_view_packed", b"rt_view_slice", b"rt_drop_slice"):
            self.assertNotIn(b"<" + name + b">", listing)

    def test_outgoing_list_packet_borrows_live_owner(self):
        self.source("""
noinline measure(list(int) values, int k) { return values[k] + values.len() }
run(int n) {
    values = [n,n+1,n+2]
    int total = 0
    for i in 0..2 { total += measure(values,i) }
    match measure(values,4) { ok(v) => print(v) panic(e) => print(e) }
    print(total, values)
}
run(4)
""")
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertNotIn(b"<rt_copy_packed>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout, b"OutOfBounds\n24 [4, 5, 6]\n")

    def test_outgoing_list_packet_borrows_nearest_live_owner(self):
        self.source("""
noinline measure(list(int) values, int k) { return values[k] + values.len() }
consume() {
    n = read_int(stdin)
    values = [n,n+1,n+2,n+3]
    wrap int total = 0
    for i in 1..16 { total += (wrap int)measure(values,i & 3) }
    print(total)
}
consume()
""")
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertNotIn(b"<rt_copy_packed>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run", stdin=b"10\n").stdout, b"248\n")

    def test_outgoing_list_packet_preserves_earlier_argument_snapshot(self):
        self.source("""
noinline measure(list(int) values, int n) { print(values, n) }
run(int n) {
    values = [n,n+1,n+2]
    measure(values,values.pop())
    print(values)
}
run(4)
""")
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        listing=self.command("build","--asm","--no-cache").stdout
        for helper in (b"<rt_copy_packed>",b"<rt_drop_packed>",b"<rt_clone_packed>"):
            self.assertNotIn(helper,listing)
        self.assertIn(b"<rt_pop_packed>",listing)
        self.assertEqual(self.command("run").stdout, b"[4, 5, 6] 6\n[4, 5]\n")
        self.source("""
noinline consume(list(int) values) heap(0,static) { return values.pop() }
print(consume([4,5,6]))
match consume([]) { panic(OutOfBounds e)=>print(e) ok(_)=>assert false }
""")
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"consume: algebraic result int",report)
        self.assertEqual(self.command("run").stdout,b"6\nOutOfBounds\n")

    def test_borrowed_span_runtime_stride(self):
        self.source("""
noinline scan(list(int) values) { return values.sum() }
run(int n, int step) {
    values = [i for i in 1..n]
    print(scan(values[step:]))
}
run(5,2)
run(5,1)
""")
        self.assertIn(b"noinline scan, typed argument frame ABI, packed list arguments", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b'12\n14\n')

    def test_borrowed_subviews_forward_static_and_dynamic(self):
        self.source("""
noinline inspect(list(int) values) { print(values,values.sum()) }
noinline reverse(list(int) values) {
    window = values[1:]
    inspect(window)
}
noinline relay(list(int) values, int step) {
    window = values[1:]
    inspect(window[step:] )
    inspect(values[-2:])
}
run(int n) {
    values = [i for i in 1..n]
    reverse(values)
    relay(values,2)
    relay(values[1:],2)
    print(values)
}
run(5)
""")
        report = self.command("lower").stdout
        self.assertIn(b"16-byte borrowed subview, static element width 4", report)
        self.assertNotIn(b"packed dynamic length/stride", report)
        for name in (b"inspect", b"reverse", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_contiguous32>", asm)
        self.assertNotIn(b"<rt_view_borrowed_dynamic>", asm)
        self.assertEqual(self.command("run").stdout,
                         b'[2, 3, 4, 5] 14\n[4, 5] 9\n[4, 5] 9\n[5] 5\n[4, 5] 9\n[1, 2, 3, 4, 5]\n')

    def test_borrowed_unit_step_subviews_avoid_general_runtime(self):
        source = """
noinline inspect(list(int) values) {
    window = values[:]
    return window.sum()
}
run(int n) {
    values = [i for i in 1..n]
    print(inspect(values),values)
}
run(5)
"""
        self.source(source)
        report = self.command("lower").stdout
        self.assertIn(b"16-byte borrowed subview, static element width 4", report)
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_view_borrowed", asm)
        self.assertEqual(self.command("run").stdout, b"15 [1, 2, 3, 4, 5]\n")
        self.source(source.replace("values[:]", "values[1:4]"))
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_view_borrowed_contiguous32>", asm)
        self.assertNotIn(b"<rt_view_borrowed>", asm)
        self.assertIn(b"inline absolute bounds",self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"9 [1, 2, 3, 4, 5]\n")

    def test_borrowed_subview_reassigned_alias_and_failure(self):
        self.source("""
noinline adjust(list(int) values, int step, bool other) {
    saved = values
    if other { saved = saved[step:] }
    return saved.sum()
}
run(int n) {
    values = [i for i in 1..n]
    print(adjust(values,2,true),adjust(values,2,false))
    match adjust(values,-1,true) { ok(v) => print(v) panic(e) => print(e) }
    print(values)
}
run(5)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline adjust, typed argument frame ABI, packed list arguments", report)
        self.assertNotIn(b"packed dynamic length/stride", report)
        self.assertEqual(self.command("run").stdout, b'12 15\nOutOfBounds\n[1, 2, 3, 4, 5]\n')

    def test_borrowed_subview_escape_and_mutation_preserve_ownership(self):
        self.source("""
noinline escape(list(int) values) { return values[1:] }
noinline edit(list(int) values) {
    window = values[1:]
    window[0] = 99
    print(window)
    return values[1]
}
run(int n) {
    values = [i for i in 1..n]
    saved = escape(values)
    values[1] = 20
    print(saved,edit(values),values)
}
run(5)
""")
        report = self.command("lower").stdout
        self.assertIn(b"noinline escape, typed argument frame ABI, packed list arguments, packed list result", report)
        self.assertIn(b"noinline edit, typed argument frame ABI, packed list arguments", report)
        self.assertEqual(self.command("run").stdout, b"[99, 3, 4, 5]\n[2, 3, 4, 5] 20 [1, 20, 3, 4, 5]\n")

    def test_native_borrowed_scalar_slice_mutation_is_independent(self):
        self.source("""
noinline check(list(int) values, int start, int end) {
    part=values[start:end]
    result=part.reversed()
    result[0]=99
    part.reverse()
    print(values,part,result)
}
check([1,2,3,4,5],1,4)
""")
        self.assertEqual(self.command("run").stdout,b"[1, 2, 3, 4, 5] [4, 3, 2] [99, 3, 2]\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline check, typed argument frame ABI, packed list arguments",report)
        self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.source("""
noinline edit(list(int) values) heap(0) {
    window=values[1:]
    window[0]=99
    return window[0]
}
run(int n) {
    values=[i for i in 1..n]
    match edit(values) { ok(v) => print(v) err(e) => print(e) }
    print(values)
}
run(5)
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\n[1, 2, 3, 4, 5]\n")
        self.assertIn(b"noinline edit, typed argument frame ABI, packed list arguments",self.command("lower").stdout)

    def test_borrowed_span_stride_invalidation(self):
        source = """
noinline inspect(list(int) values, int index) { return values[index] }
run(int n) {
    values = [i for i in 1..n]
    print(inspect(values[1:],1))
}
run(5)
"""
        self.source(source)
        self.assertIn(b"packed list arguments", self.command("lower").stdout)
        self.command("build", "-j4")
        before = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), before)
        self.source(source.replace("print(inspect(values[1:],1))",
                                   "print(inspect(values[1:],1),inspect(values,1))"))
        self.assertNotIn(b"packed dynamic length/stride", self.command("lower").stdout)
        self.command("build", "-j4")
        after = (self.work / "main").read_bytes()
        self.assertNotEqual(before, after)
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), after)
        self.assertEqual(self.command("run").stdout, b"3 2\n")

    def test_borrowed_contiguous_spans_after_explicit_owner_copy(self):
        source="""
noinline opaque(list(int) values) {
    values.append(99)
    print(values.len())
}
noinline scan(list(int) values) { print(values, values.sum()) }
run(int n, int step) {
    values = [i for i in 1..n]
    opaque(values)
    scan(values[step:])
    scan(values[-2:])
}
run(5,2)
"""
        self.reject(source, "requires copy(argument)")
        self.source(source.replace("opaque(values)", "opaque(copy(values))"))
        report = self.command("lower").stdout
        self.assertIn(b"noinline opaque, typed argument frame ABI, private native list argument transfer", report)
        self.assertIn(b"noinline scan, typed argument frame ABI, packed list arguments", report)
        self.assertNotIn(b"<rt_view_words>", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout, b'6\n[3, 4, 5] 12\n[4, 5] 9\n')

    def test_borrowed_mixed_lane_strided_packet(self):
        self.source("""
noinline inspect(list(int) values, list(double) weights, int k) {
    print(values[k], weights[k], values.len(), weights.len(), values.sum(), weights.sum())
}
run(int n) {
    values = [n,n+1,n+2,n+3]
    weights = [1.5,2.5,3.5,4.5]
    inspect(values[1:],weights[:3],1)
    inspect(values,weights[2:],0)
}
run(1)
""")
        self.assertIn(b"noinline inspect, typed argument frame ABI, packed list arguments",
                      self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b'3 2.5 3 3 9 7.5\n1 3.5 4 2 10 8.0\n')

    def test_borrowed_span_mixed_strides_and_aliases(self):
        self.source("""
noinline inspect(list(int) values) {
    print(values, values.len(), values.count(3), values.sum())
    match values[-1] { ok(v) => print(v) panic(e) => print(e) }
}
noinline choose(list(int) left, list(int) right, bool other) {
    saved = left
    if other { saved = right }
    inspect(saved)
}
run(int n, int step) {
    values = [i for i in 1..n]
    choose(values,values[1:],true)
    choose(values,values[-2:],false)
    choose(values[1:4],values[step:],true)
    choose(values[2:2],values[2:2],false)
}
run(5,2)
""")
        report = self.command("lower").stdout
        for name in (b"inspect", b"choose"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        self.assertEqual(self.command("run").stdout,
                         b'[2, 3, 4, 5] 4 1 14\n5\n[1, 2, 3, 4, 5] 5 1 15\n5\n[3, 4, 5] 3 1 12\n5\n[] 0 0 0\nOutOfBounds\n')

    def test_borrowed_packed_list_forwarding_branch_aliases(self):
        self.source("""
noinline sum_values(list(int) values) { return values.sum() }
noinline choose(list(int) left, list(int) right, bool other) {
    saved = left
    if other { saved = right }
    return sum_values(saved)
}
run(int n) {
    a = [n,n+1]
    b = [n+2,n+3]
    print(choose(a,b,true), choose(a,b,false), a, b)
}
run(2)
""")
        report = self.command("lower").stdout
        for name in (b"sum_values", b"choose"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        self.assertEqual(self.command("run").stdout, b"9 5 [2, 3] [4, 5]\n")

    def test_packed_list_argument_mutation_requires_explicit_copy(self):
        source="""
noinline change(list(int) values) {
    values.append(7)
    print(values)
}
run(int n) {
    values = [n,n+1]
    change(values)
    print(values)
}
run(3)
"""
        self.reject(source, "requires copy(argument)")
        self.source(source.replace("change(values)", "change(copy(values))"))
        self.assertIn(b"noinline change, typed argument frame ABI, private native list argument transfer", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"[3, 4, 7]\n[3, 4]\n")

    def test_owned_packed_list_results_and_caller_copy(self):
        self.source("""
noinline make(int n) { return [n,n+1,n+2] }
noinline relay(int n) { return make(n) }
noinline measure(list(int) values) { return values.sum() }
run(int n) {
    xs = relay(n)
    saved = copy(xs)
    xs.append(9)
    print(xs, saved, measure(saved))
}
run(3)
""")
        report = self.command("lower").stdout
        for name in (b"make", b"relay"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list result", report)
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_move_unique_packed>", listing)
        for name in (b"rt_copy_packed", b"rt_move_packed", b"rt_drop_packed"):
            self.assertNotIn(b"<" + name + b">", listing)
        self.assertEqual(self.command("run").stdout, b"[3, 4, 5, 9] [3, 4, 5] 12\n")

    def test_statically_owned_staged_list_across_scalar_calls(self):
        source="""
noinline left(int bias,list(int) xs) { return xs.sum()+bias }
noinline right(list(int) xs,int bias) { return xs.sum()+bias }
noinline both(list(int) xs,int extra) { return xs.sum()+extra }
run(int n) {
    a=[n,n+1]
    print(a,left(5,a))
    b=[n+2,n+3]
    print(b,right(b,7))
    c=[n+4,n+5]
    print(both(c,right(c,1)))
}
run(2)
"""
        self.source(source)
        for profile in ("v1","v3"):
            flags=("--target="+profile,)
            self.assertEqual(self.command("run",*flags).stdout,b"[2, 3] 10\n[4, 5] 16\n27\n")
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_move_unique_packed>",listing)
            for name in (b"rt_copy_packed",b"rt_move_packed",b"rt_drop_packed"):
                self.assertNotIn(b"<"+name+b">",listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.output("""
noinline change(copy list(int) xs) { xs[0]=99; return xs.sum() }
noinline combine(list(int) xs,int total) { return xs.sum()+total }
run(int n) {
    xs=[n,n+1]
    print(xs,change(xs),xs,combine(xs,change(xs)))
}
run(3)
""", "[3, 4] 103 [3, 4] 110\n")
        self.output("""
noinline measure(list(int) values,int d) { return values[0]/d }
noinline run(int d) { xs=[8,9]; print(xs,measure(xs,d)); return 1 }
match run(0) { ok(v) => print("unexpected") panic(p) => print("failed") }
run(2)
""", "failed\n[8, 9] 4.0\n")

    def test_unique_static_piece_results_transfer_and_forward(self):
        self.source(r"""
noinline raw() {return "a,b,,c".split(",")}
noinline suffix(int n) {return "abc,def,ghi"[n:].split(",")}
noinline wide(int n) {return utf16("x😀\nβ\n")[n:].lines()}
noinline choose(bool b) {if b {return raw()}; return "d,e".split(",")}
noinline forward(int n) {return suffix(n)}
run() {
    raw()
    a=choose(true)
    b=choose(false)
    w=wide(1)
    p=forward(1)
    print(a.len(),a[0],a[-1],b.join("|"),w[0],w[1],p.join("|"))
    wrap int total=0
    for i in 1..20 {
        pieces=forward(1)
        total+=(wrap int)(pieces.len()+pieces[0].len()+pieces[-1].len())
    }
    print(total)
}
run()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,
                             "4 a c d|e 😀 β bc|def|ghi\n160\n".encode())
            report=self.command("lower",*flags).stdout
            for name in (b"raw",b"suffix",b"wide",b"choose",b"forward"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, unique static text piece result",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for name in (b"rt_move_unique_packed",b"rt_split_unique_view_list_span",b"rt_lines_unique_view_list_span16",
                         b"rt_print_text_span",b"rt_join_unique_borrowed_view_list_header",b"rt_drop_unique_packed"):
                self.assertIn(b"<"+name,listing)
            for name in (b"rt_result",b"rt_copy_view_list",b"rt_move_view_list",b"rt_drop_view_list",
                         b"rt_copy_packed",b"rt_move_packed",b"rt_drop_packed",b"rt_get"):
                self.assertNotIn(b"<"+name+b">",listing)
            binary=(self.work/"main").read_bytes()
            self.command("build",*flags,"-j4")
            self.assertEqual((self.work/"main").read_bytes(),binary)
        # A read-only projected-element call uses a span packet and no
        # longer rejects the static piece result for other callers.
        self.source("""
noinline parts() {return "a,b".split(",")}
noinline show(str x) {print(x)}
run() {
    p=parts()
    show(p[0])
    print(parts()[1])
}
run()
""")
        self.assertEqual(self.command("run").stdout,b"a\nb\n")
        self.assertIn(b"noinline parts, typed argument frame ABI, unique static text piece result",
                      self.command("lower").stdout)
        self.source("""
noinline parts() {return "a,b".split(",")}
noinline consume() heap(1024) {
    for i in 1..2000 {parts()}
    print("ok")
}
noinline fail() heap(0) {parts()}
consume()
match fail() {err(e) => print(e)}
""")
        self.assertEqual(self.command("run").stdout,b"ok\nOutOfMemory\n")
        self.assertIn(b"noinline parts, typed argument frame ABI, unique static text piece result",
                      self.command("lower").stdout)
        self.source('noinline bad(){s=read_line(stdin);return s.split(",")}\nprint(bad()[0])')
        self.assertIn(b"cannot escape its local owner",self.command("check",status=1).stderr)

    def test_unique_caller_borrowed_piece_results_and_loop_lifetimes(self):
        self.source("""
noinline parts(tainted str text) {return text[1:].split(",")}
noinline relay(tainted str text) {return parts(text)}
run() {
    text=read_line(stdin)
    tainted int64 total=0
    for i in 1..20 {
        p=relay(text)
        total+=p.len()+p[0].len()+p[1].len()
    }
    print(total)
}
run()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"xabc,def\n").stdout,b"160\n")
            report=self.command("lower",*flags).stdout
            for name in (b"relay",b"parts"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, unique caller-borrowed text piece result",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"rt_split_unique_view_list_span",b"rt_move_unique_packed",b"rt_release_unique_packed_frame"):
                self.assertIn(b"<"+helper,listing)
            for helper in (b"rt_move_whole_text",b"rt_copy_whole_text",b"rt_drop_whole_text",b"rt_result",
                           b"rt_copy",b"rt_drop",b"rt_move_packed",b"rt_copy_packed",b"rt_drop_packed"):
                self.assertNotIn(b"<"+helper+b">",listing)
        self.source(r"""
noinline parts(tainted utf16 text) {return text[1:].lines()}
noinline relay(tainted utf16 text) {return parts(text)}
run() {
    text=utf16(read_line(stdin))+utf16("\nβ")
    v=text[0:]
    p=relay(v)
    print(p.len(),p[0],p[-1],p.join(utf16("|")))
}
run()
""")
        self.assertEqual(self.command("run",stdin=b"xabc\n").stdout,"2 abc β abc|β\n".encode())
        report=self.command("lower").stdout
        for name in (b"relay",b"parts"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, unique caller-borrowed text piece result, 16-byte borrowed text span",report)
        self.source("""
noinline choose(tainted str text,bool b) {if b {return text.split(",")};return "x,y".split(",")}
run() {
    s=read_line(stdin)
    a=choose(s,true)
    b=choose(s[1:],false)
    print(a[0],b[0],b[1])
    s[0]=(uint8)90
    print(s)
}
run()
""")
        self.assertEqual(self.command("run",stdin=b"abc,def\n").stdout,b"abc x y\nZbc,def\n")
        self.assertIn(b"noinline choose, typed argument frame ABI, unique caller-borrowed text piece result",
                      self.command("lower").stdout)
        self.source("""
noinline parts(tainted str text) {return text.split(",")}
noinline lookup(tainted str text,int n) {p=parts(text);return p[n].len()}
s=read_line(stdin)
match lookup(s,3) {ok(v)=>print(v) panic(e)=>print(e)}
match lookup(s,0) {ok(v)=>print(v) panic(e)=>print(e)}
print(s)
""")
        self.assertEqual(self.command("run",stdin=b"abc,def\n").stdout,b"OutOfBounds\n3\nabc,def\n")
        self.assertIn(b"noinline parts, typed argument frame ABI, unique caller-borrowed text piece result",
                      self.command("lower").stdout)
        self.source("""
noinline parts(tainted str text) {return text.split(",")}
noinline show(tainted str text) {print(text)}
s=read_line(stdin)
p=parts(s)
show(p[0])
print(parts(s)[1])
""")
        self.assertEqual(self.command("run",stdin=b"abc,def\n").stdout,b"abc\ndef\n")
        self.assertIn(b"noinline parts, typed argument frame ABI, unique caller-borrowed text piece result",self.command("lower").stdout)
        self.source("""
noinline parts(tainted str text) {return text.split(",")}
s=read_line(stdin)
p=parts(s)
s[0]=(uint8)90
print(p[0])
""")
        self.assertIn(b"cannot be used after its source",self.command("check",status=1).stderr)

    def test_flat_static_text_product_results_and_forwarded_arguments(self):
        self.source("""
dataclass Inner { int n; str text }
dataclass Label { Inner inside; utf16 wide; bool ok; double value }
noinline make(int n) {
    if n>0 {return Label(Inner(n,"yes"),utf16("αβ"),true,2.5)}
    return Label(Inner(n,"no"),utf16("Ω"),false,0.5)
}
noinline relay(int n) {return make(n)}
noinline measure(Label p) {return p.inside.n+p.inside.text.len()+p.wide.len()}
run(){
    for i in -1..1 {
        p=relay(i)
        print(p.inside.text,p.wide,p.ok,p.value,measure(p))
    }
}
run()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,
                             "no Ω false 0.5 2\nno Ω false 0.5 3\nyes αβ true 2.5 6\n".encode())
            report=self.command("lower",*flags).stdout
            for name in (b"make",b"relay"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, flat native scalar/static-text product result",report)
            self.assertIn(b"noinline measure, typed argument frame ABI",report)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"rt_result",b"rt_copy",b"rt_drop",b"rt_move",b"rt_copy_whole_text",b"rt_drop_whole_text"):
                self.assertNotIn(b"<"+helper+b">",asm)
        self.command("build","--no-cache")
        cold=(self.work/"main").read_bytes()
        self.command("build")
        self.command("build")
        self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
dataclass Pair { int n; str text }
noinline make() {return Pair(7,"abc")}
noinline relay() {return make()}
p=relay()
print(p.n,p.text)
""")
        self.assertEqual(self.command("run").stdout,b"7 abc\n")
        self.assertEqual(self.command("lower").stdout.count(b"flat native scalar/static-text product result"),2)
        self.source("""
dataclass Pair { int n; str text }
noinline make(int n) { return Pair(10 % n,"ok") }
noinline run(int n) {p=make(n);return p.n+p.text.len()}
match run(2) {ok(v)=>print(v) panic(e)=>print(e)}
match run(0) {ok(v)=>print(v) panic(e)=>print(e)}
""")
        self.assertEqual(self.command("run").stdout,b"2\nDivisionByZero\n")
        self.assertIn(b"flat native scalar/static-text product result",self.command("lower").stdout)
        self.source("""
dataclass Pair { int n; str text }
noinline make(int n) { print(n);return Pair(n,"abc") }
make(9)
p=make(7)
print(p.n,p.text)
""")
        self.assertEqual(self.command("run").stdout,b"9\n7\n7 abc\n")
        self.assertEqual(self.command("lower").stdout.count(b"flat native scalar/static-text product result"),2)
        self.source("""
dataclass Pair { int n; tainted str text }
noinline make(int n) {return Pair(n,copy(read_line(stdin)))}
p=make(7)
print(p.n,p.text)
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"7 abc\n")
        self.assertNotIn(b"flat native scalar/static-text product result",self.command("lower").stdout)
        self.source("""
dataclass Pair { int n; str text }
noinline make(int n) {return Pair(n,"abc")}
p=make(7)
xs=[p]
print(xs[0].n,xs[0].text)
""")
        self.assertEqual(self.command("run").stdout,b"7 abc\n")
        self.assertNotIn(b"flat native scalar/static-text product result",self.command("lower").stdout)

    def test_flat_owned_text_product_results_transfer_each_owner(self):
        self.source("""
dataclass Label { int n; tainted str raw; utf16 static_text; tainted utf16 wide }
noinline make(int n,tainted str text) {return Label(n,copy(text),utf16("β"),utf16(text))}
noinline relay(int n,tainted str text) {return make(n,text)}
run(){
    text=read_line(stdin)
    p=relay(7,text)
    print(p.n,p.raw,p.static_text,p.wide,text)
}
run()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"abc\n").stdout,"7 abc β abc abc\n".encode())
            report=self.command("lower",*flags).stdout
            for name in (b"make",b"relay"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, flat native scalar/unique-text product result",report)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"rt_move_unique_whole_text",b"rt_release_unique_whole_frame",b"rt_unique_clone_native_text",
                           b"rt_unique_transcode_native"):
                self.assertIn(b"<"+helper+b">",asm)
            for helper in (b"rt_result",b"rt_copy",b"rt_drop",b"rt_move",
                           b"rt_copy_whole_text",b"rt_drop_whole_text",b"rt_move_whole_text"):
                self.assertNotIn(b"<"+helper+b">",asm)
        self.source("""
dataclass Pair { int n; tainted str text }
noinline make(int n,tainted str text) {return Pair(n,copy(text))}
noinline relay(int n,tainted str text) {return make(n,text)}
run(){
    text=read_line(stdin)
    tainted int64 total=0
    for i in 1..10 {p=relay(i,text);total+=p.n+p.text.len()}
    print(total,text)
}
run()
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"85 abc\n")
        self.assertIn(b"noinline relay, typed argument frame ABI, flat native scalar/unique-text product result",self.command("lower").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        for helper in (b"rt_copy_whole_text",b"rt_move_whole_text",b"rt_drop_whole_text",b"rt_result"):
            self.assertNotIn(b"<"+helper+b">",asm)
        self.source("""
dataclass Pair { int n; tainted str left; tainted str right }
noinline make(int n) {
    a=read_line(stdin)
    k=10 % n
    b=read_line(stdin)
    return Pair(k,a,b)
}
noinline run(int n) {p=make(n);print(p.left,p.right);return p.n}
match run(3) {ok(v)=>print(v) panic(e)=>print(e)}
match run(0) {ok(v)=>print(v) panic(e)=>print(e)}
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\nc\n").stdout,b"a b\n1\nDivisionByZero\n")
        self.assertIn(b"flat native scalar/unique-text product result",self.command("lower").stdout)
        self.source("""
dataclass Pair { int n;tainted str text }
noinline make(int n,tainted str text){return Pair(n,copy(text))}
run(){text=read_line(stdin);make(1,text);p=make(2,text);print(p.n,p.text,text)}
run()
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"2 abc abc\n")
        self.assertEqual(self.command("lower").stdout.count(b"flat native scalar/unique-text product result"),2)
        self.source("""
dataclass Pair { tainted str a; tainted str b }
noinline make(int n){s=read_line(stdin);return Pair(s,s)}
p=make(0)
print(p.a,p.b)
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"abc abc\n")
        self.assertNotIn(b"flat native scalar/unique-text product result",self.command("lower").stdout)

    def test_flat_product_static_text_requires_every_direct_caller(self):
        source = """
struct Bag {str text;str query;str replacement}
noinline change(Bag b) {return Bag(b.text.replace(b.query,b.replacement),b.query,b.replacement)}
let b=Bag("ababab","ab","x")
let u=change(b)
let v=change(Bag("zzz","z","q"))
print(u.text,u.query,u.replacement,v.text,v.query,v.replacement,b.text)
"""
        expected=b"xxx ab x qqq z q ababab\n"
        for target in ("v1","v2","v3","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"noinline change, typed argument frame ABI, flat native scalar/unique-text product result"),2)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"rt_copy",b"rt_drop",b"rt_move",b"rt_result",b"rt_copy_whole_text"):
                self.assertNotIn(b"<"+helper+b">",asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
            self.source(source+"""
let n=read_int(stdin)
let dynamic=change(Bag("12 12",str(n),"y"))
print(dynamic.text,dynamic.query,dynamic.replacement)
""")
            self.assertEqual(self.command("run",*flags,stdin=b"12\n").stdout,expected+b"y y 12 y\n")
            self.assertNotIn(b"flat native scalar/unique-text product result",self.command("lower",*flags).stdout)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
struct Bag {
    str text
    str query
    str replacement
    set_query(int n) { query=str(n) }
}
noinline change(Bag b) {return Bag(b.text.replace(b.query,b.replacement),b.query,b.replacement)}
let a=Bag("ababab","ab","x")
let u=change(a)
print(u.text,u.query,u.replacement)
mut b=Bag("12 12","12","y")
let n=read_int(stdin)
b.set_query(n)
let v=change(b)
print(v.text,v.query,v.replacement)
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"xxx ab x\ny2 y2 1 y\n")
        self.assertNotIn(b"flat native scalar/unique-text product result",self.command("lower").stdout)

    def test_flat_native_packed_list_product_results(self):
        self.source("""
dataclass Inner { list(int) values; str name }
dataclass Outer { int n; Inner item; list(uint8) small; tainted str text }
noinline make(int n,tainted str text) {return Outer(n,Inner([n,n+1],"ok"),[(uint8)n,(uint8)9],copy(text))}
noinline relay(int n,tainted str text) {return make(n,text)}
run(){text=read_line(stdin);p=relay(7,text);print(p.n,p.item.values,p.item.name,p.small,p.text,text)}
run()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"abc\n").stdout,b"7 [7, 8] ok [7, 9] abc abc\n")
            report=self.command("lower",*flags).stdout
            for name in (b"make",b"relay"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, flat native unique packed-list product result",report)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"rt_move_unique_packed",b"rt_move_unique_whole_text",b"rt_release_unique_packed_frame"):
                self.assertIn(b"<"+helper+b">",asm)
            for helper in (b"rt_result",b"rt_copy",b"rt_drop",b"rt_move",b"rt_copy_packed",b"rt_drop_packed",
                           b"rt_move_packed",b"rt_copy_whole_text",b"rt_drop_whole_text"):
                self.assertNotIn(b"<"+helper+b">",asm)
        self.source("""
class Pair { int n; list(int) values }
noinline make(int n){return Pair(n,[n,n+1,n+2])}
p=make(7)
p.values.append(10)
p.values[0]=6
print(p.n,p.values)
""")
        self.assertEqual(self.command("run").stdout,b"7 [6, 8, 9, 10]\n")
        self.assertIn(b"native indexed store, statically unique owner",self.command("lower").stdout)
        self.assertIn(b"flat native unique packed-list product result",self.command("lower").stdout)
        self.source("""
dataclass Pair { int n; list(int) values }
noinline make(int n){return Pair(n,[n,n+1,n+2])}
noinline measure(Pair p){return p.n+p.values.sum()}
print(measure(make(7)))
""")
        self.assertEqual(self.command("run").stdout,b"31\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline make, typed argument frame ABI, flat native unique packed-list product result",report)
        self.assertIn(b"noinline measure, typed argument frame ABI, packed list arguments",report)
        self.source("""
dataclass Pair { int n; list(int) values; list(int) others }
noinline make(int n){a=[n,n+1];k=10%n;b=[k,k+1];return Pair(k,a,b)}
noinline run(int n){p=make(n);print(p.values,p.others);return p.n}
match run(3) {ok(v)=>print(v) panic(e)=>print(e)}
match run(0) {ok(v)=>print(v) panic(e)=>print(e)}
""")
        self.assertEqual(self.command("run").stdout,b"[3, 4] [1, 2]\n1\nDivisionByZero\n")
        self.assertIn(b"flat native unique packed-list product result",self.command("lower").stdout)
        self.source("""
dataclass Pair { int n; list(int) values }
noinline make(int n){print(n);return Pair(n,[n,n+1,n+2])}
make(4)
p=make(7)
print(p.n,p.values)
""")
        self.assertEqual(self.command("run").stdout,b"4\n7\n7 [7, 8, 9]\n")
        self.assertEqual(self.command("lower").stdout.count(b"flat native unique packed-list product result"),2)
        self.source("""
dataclass Pair { list(int) a; list(int) b }
noinline make(int n){xs=[n,n+1];return Pair(xs,xs)}
p=make(7)
print(p.a,p.b)
""")
        self.assertEqual(self.command("run").stdout,b"[7, 8] [7, 8]\n")
        self.assertNotIn(b"flat native unique packed-list product result",self.command("lower").stdout)

    def test_direct_product_forwarding_has_no_intermediate_owner_frame(self):
        self.source("""
dataclass Mixed { int n; list(int) a; tainted str b; str static_text }
noinline make(int n,tainted str text) {a=[n,n+1];k=10%n;return Mixed(k,a,copy(text),"ok")}
noinline first(int n,tainted str text){return make(n,text)}
noinline second(int n,tainted str text){return first(n,text)}
noinline run(int n,tainted str text){p=second(n,text);print(p.a,p.b,p.static_text);return p.n}
text=read_line(stdin)
second(2,text)
match run(3,text) {ok(v)=>print(v) panic(e)=>print(e)}
match run(0,text) {ok(v)=>print(v) panic(e)=>print(e)}
print(text)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"abc\n").stdout,b"[3, 4] abc ok\n1\nDivisionByZero\nabc\n")
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for name,callee in ((b"second",b"first"),(b"first",b"make")):
                body=listing.split(name+b":\n",1)[1].split(callee+b":\n",1)[0]
                self.assertIn(b"mov rsi, r13",body)
                self.assertIn(b"<"+callee+b">",body)
                for helper in (b"rt_result",b"rt_move_unique_whole_text",b"rt_move_unique_packed",
                               b"rt_release_unique_whole_frame",b"rt_release_unique_packed_frame"):
                    self.assertNotIn(b"<"+helper+b">",body)
        self.command("build","--no-cache")
        cold=(self.work/"main").read_bytes()
        self.command("build")
        self.command("build")
        self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
dataclass Pair { int n; list(int) values }
noinline make(list(int) xs) {return Pair(xs.sum(),[xs[0],xs[-1]])}
noinline relay(list(int) xs) {return make(xs)}
p=relay([2,3,4])
print(p.n,p.values)
""")
        self.assertEqual(self.command("run").stdout,b"9 [2, 4]\n")
        body=self.command("build","--asm","--no-cache").stdout.split(b"relay:\n",1)[1].split(b"make:\n",1)[0]
        self.assertNotIn(b"<rt_move_unique_packed>",body)
        self.assertNotIn(b"<rt_release_unique_packed_frame>",body)
        self.source("""
dataclass Pair { int n; tainted str text }
noinline make(int n,tainted str text){return Pair(n,copy(text))}
noinline relay(int n,tainted str text){local=copy(text);return make(n,local)}
run(){s=read_line(stdin);p=relay(7,s);print(p.n,p.text,s)}
run()
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"7 abc abc\n")
        body=self.command("build","--asm","--no-cache").stdout.split(b"relay:\n",1)[1].split(b"make:\n",1)[0]
        self.assertIn(b"<rt_drop_unique_whole_text>",body)
        self.assertIn(b"<rt_move_unique_whole_text>",body)

    def test_unique_multi_origin_borrowed_piece_results(self):
        self.source("""
noinline choose(tainted str a,tainted str b,bool left) {
    if left {return a[1:].split(",")}
    return b[1:].split(",")
}
noinline relay(tainted str a,tainted str b,bool left) {return choose(a,b,left)}
run() {
    a=read_line(stdin)
    b=read_line(stdin)
    tainted int64 total=0
    for i in 1..10 {
        p=relay(a,b,(i&1)==0)
        total+=p.len()+p[0].len()+p[1].len()
    }
    print(total)
    a[0]=(uint8)90
    b[0]=(uint8)89
    print(a,b)
}
run()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"xabc,def\nyq,rs\n").stdout,
                             b"65\nZabc,def Yq,rs\n")
            report=self.command("lower",*flags).stdout
            for name in (b"relay",b"choose"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, unique caller-borrowed text piece result",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"rt_copy_whole_text",b"rt_drop_whole_text",b"rt_move_whole_text",
                           b"rt_result",b"rt_copy",b"rt_drop"):
                self.assertNotIn(b"<"+helper+b">",listing)
        self.source(r"""
noinline choose(tainted utf16 a,utf16 b,bool left) {
    if left {return a[1:].lines()}
    return b[1:].lines()
}
noinline relay(tainted utf16 a,utf16 b,bool left) {return choose(a,b,left)}
run() {
    a=utf16(read_line(stdin))+utf16("\nβ")
    b=utf16("yq\nrs")
    p=relay(a,b,true)
    q=relay(a,b,false)
    print(p[0],p[1],q[0],q[1],p.len(),q.len())
}
run()
""")
        self.assertEqual(self.command("run",stdin=b"xabc\n").stdout,"abc β q rs 2 2\n".encode())
        report=self.command("lower").stdout
        for name in (b"relay",b"choose"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, unique caller-borrowed text piece result",report)
        for owner in ("a","b"):
            self.source(f"""
noinline choose(tainted str a,tainted str b,bool left) {{
    if left {{return a.split(",")}}
    return b.split(",")
}}
run(bool left) {{
    a=read_line(stdin)
    b=read_line(stdin)
    p=choose(a,b,left)
    {owner}[0]=(uint8)90
    print(p[0])
}}
run(true)
""")
            self.assertIn(b"cannot be used after its source",self.command("check",status=1).stderr)

    def test_unique_packed_list_results_transfer_across_calls(self):
        self.source("""
noinline make(int n) { return [n,n+1,n+2] }
noinline relay(int n) { return make(n) }
noinline measure(list(int) values) { return values.sum() }
noinline again(list(int) values) { return [values[0], values[2]] }
noinline maybe(int n) {
    if n == 0 { return none }
    return [n,n+1]
}
run(int n) {
    xs = relay(n)
    print(xs.sum(), measure(xs), again(xs).sum())
    xs = relay(n+1)
    saved = copy(xs)
    xs.append(9)
    print(xs.sum(), saved.sum())
    relay(n)
    print(maybe(n).sum())
}
consume(int n) {
    wrap int total = 0
    for i in 1..1000 { total += (wrap int)measure(relay(n)) }
    print(total)
}
run(3)
consume(2)
""")
        report = self.command("lower").stdout
        for name in (b"make", b"relay", b"maybe"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list result, statically unique result owner", report)
        listing = self.command("build", "--asm", "--no-cache").stdout
        for name in (b"rt_move_unique_packed", b"rt_new_unique_packed", b"rt_drop_unique_packed", b"rt_clone_unique_packed"):
            self.assertIn(b"<" + name + b">", listing)
        for name in (b"rt_move_packed", b"rt_copy_packed", b"rt_drop_packed", b"rt_new_packed"):
            self.assertNotIn(b"<" + name + b">", listing)
        self.assertIn(b"noinline again, typed argument frame ABI, packed list arguments, packed list result, statically unique result owner", report)
        self.assertEqual(self.command("run").stdout, b"12 12 8\n24 15\n7\n9000\n")
        first = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), first)

    def test_reassigned_packed_list_keeps_its_length_through_a_loop(self):
        self.source("""
noinline one() {
    list(int) acc = [1]
    return acc
}
noinline gather(list(int) xs) {
    list(int) acc = [5]
    acc = one()
    for v in xs { acc.append(v) }
    return acc
}
print(gather([7, 8]), gather([]).len())
""")
        self.assertEqual(self.command("run").stdout, b"[1, 7, 8] 1\n")

    def test_owned_packed_list_result_absence_and_heap_failure(self):
        self.source("""
noinline make(int n) {
    if n == 0 { return none }
    return [n,n+1]
}
run(int n) {
    xs = [7,8]
    match xs = make(n) { ok(_) => print(xs) none => print(xs) }
}
run(0)
run(3)
""")
        self.assertIn(b"noinline make, typed argument frame ABI, packed list result", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"[7, 8]\n[3, 4]\n")
        self.source("""
noinline make(int n) heap(0) { return [n] }
run(int n) {
    xs = [7,8]
    match xs = make(n) { ok(_) => print(xs) err(e) => print(e,xs) }
}
run(3)
""")
        self.assertIn(b"noinline make, typed argument frame ABI, packed list result", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"OutOfMemory [7, 8]\n")

    def test_scalar_returned_range_is_a_unique_native_result(self):
        self.source("""
noinline cut(int n) {
    xs=[n,n+1,n+2,n+3]
    return xs[1:]
}
noinline relay(int n) { return cut(n) }
noinline choose(bool flag) {
    xs=[1,2,3,4]
    if flag { return xs[1:] }
    return xs
}
a=relay(10)
a.append(99)
b=choose(true)
c=choose(false)
b[0]=77
print(a,b,c)
""")
        self.assertEqual(self.command("run").stdout,b"[11, 12, 13, 99] [77, 3, 4] [1, 2, 3, 4]\n")
        lower=self.command("lower").stdout
        for name in (b"cut",b"relay",b"choose"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, packed list result",lower)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_packed>",listing)

    def test_native_returned_borrowed_scalar_range_is_independent(self):
        self.source("""
noinline tail(list(int) values) { return values[1:] }
noinline relay(list(int) values) { return tail(values) }
noinline fixed(int n) {
    int values[3] = [n,n+1,n+2]
    return relay(values)
}
run(int n) {
    values=[i for i in 1..n]
    saved=relay(values)
    values[1]=20
    saved[0]=99
    print(saved,values,fixed(n))
}
run(5)
""")
        self.assertEqual(self.command("run").stdout,b"[99, 3, 4, 5] [1, 20, 3, 4, 5] [6, 7]\n")
        lower=self.command("lower").stdout
        for name in (b"tail",b"relay"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, packed list arguments, packed list result",lower)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_packed>",listing)

    def test_native_nested_borrowed_ranges_have_one_independent_owner(self):
        self.source("""
noinline tail(list(int) values,int start,int end) { return values[start:end][1:] }
run(int n) {
    values=[i for i in 1..n]
    saved=tail(values,1,n)
    values[2]=77
    saved[0]=99
    print(saved,values)
    match tail(values,-1,n) { ok(v) => print(v) panic(e) => print(e) }
}
run(5)
""")
        self.assertEqual(self.command("run").stdout,b"[99, 4, 5] [1, 2, 77, 4, 5]\nOutOfBounds\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline tail, typed argument frame ABI, packed list arguments, packed list result",report)
        self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
        self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_words>",listing)
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.source("""
noinline check(list(int) values,int start,int end) {
    window=values[start:end][1:]
    window.reverse()
    window[0]=99
    print(values,window)
}
check([1,2,3,4,5],1,5)
""")
        self.assertEqual(self.command("run").stdout,b"[1, 2, 3, 4, 5] [99, 4, 3]\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline check, typed argument frame ABI, packed list arguments",report)
        self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
        self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
        self.source("""
noinline tail(list(int) a,list(int) b,bool flag) {
    window=a[:]
    if flag { window=b[:] }
    return window[1:]
}
run(int n) {
    a=[n,n+1,n+2]
    b=[n+10,n+11,n+12]
    x=tail(a,b,false)
    y=tail(a,b,true)
    a[1]=77
    b[1]=99
    print(x,y,a,b)
}
run(3)
""")
        self.assertEqual(self.command("run").stdout,b"[4, 5] [14, 15] [3, 77, 5] [13, 99, 15]\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline tail, typed argument frame ABI, packed list arguments, packed list result",report)
        self.assertEqual(report.count(b"16-byte statically selected borrowed scalar snapshot"),2)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)

    def test_native_independent_return_ranges_from_different_sources(self):
        self.source("""
noinline choose(list(int) a,list(int) b,bool first) {
    if first { return a[1:] }
    return b[:2]
}
noinline local(int n,bool first) {
    a=[n,n+1,n+2,n+3]
    b=[n+10,n+11,n+12]
    if first { return a[1:] }
    return b[:2]
}
run(int n) {
    a=[n,n+1,n+2,n+3]
    b=[n+10,n+11,n+12]
    x=choose(a,b,true)
    y=choose(a,b,false)
    a[1]=77
    b[0]=99
    x[0]=88
    print(x,y,a,b,local(n,true),local(n,false))
}
run(3)
""")
        self.assertEqual(self.command("run").stdout,b"[88, 5, 6] [13, 14] [3, 77, 5, 6] [99, 14, 15] [4, 5, 6] [13, 14]\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline choose, typed argument frame ABI, packed list arguments, packed list result",report)
        self.assertIn(b"noinline local, typed argument frame ABI, packed list result",report)
        self.assertEqual(report.count(b"16-byte statically selected independent scalar snapshot"),2)
        self.assertEqual(report.count(b"move dead scalar owner into independent range"),2)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertIn(b"<rt_take_unique_range>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)

    def test_native_returned_scalar_range_abi_rejection_reselects_arguments(self):
        source="""
noinline escape(list(int) values) { return values[1:] }
run(int n) {
    values=[i for i in 1..n]
    saved=escape(values)
    values[1]=20
    print(saved,values)
}
run(5)
"""
        self.source(source)
        self.assertIn(b"noinline escape, typed argument frame ABI, packed list arguments, packed list result",
                      self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout,b"[2, 3, 4, 5] [1, 20, 3, 4, 5]\n")
        # This consumer cannot yet accept the typed unique result. The
        # direct argument packet must be reselected as well; otherwise the
        # generic range operation would receive pointer/count storage.
        self.source(source.replace("saved=escape(values)","saved=[escape(values)]"))
        self.assertNotIn(b"noinline escape, typed argument frame ABI, packed list arguments",self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout,b"[[2, 3, 4, 5]] [1, 20, 3, 4, 5]\n")
        self.command("build")
        cached=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),cached)
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"[2, 3, 4, 5] [1, 20, 3, 4, 5]\n")

    def test_packed_list_result_view_uses_generic_fallback(self):
        self.source("""
noinline make(int n) { return [n,n+1,n+2] }
noinline relay(int n) { return make(n) }
run(int n) {
    xs = relay(n)
    print(xs[:])
}
run(3)
""")
        # Preserve the historical replay identity while requiring the
        # replacement native path rather than the former fallback.
        report=self.command("lower").stdout
        self.assertIn(b", packed list result, statically unique result owner",report)
        self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
        self.assertEqual(self.command("run").stdout, b'[3, 4, 5]\n')
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_packed>",listing)

    def test_native_slice_of_unique_result_survives_source_change(self):
        self.source("""
noinline make(int n) { return [n,n+1,n+2,n+3] }
noinline relay(int n) { return make(n) }
run(int n) {
    xs=relay(n)
    saved=xs[1:]
    xs[1]=44
    saved[1]=55
    print(saved,xs)
}
run(3)
""")
        self.assertEqual(self.command("run").stdout,b"[4, 55, 6] [3, 44, 5, 6]\n")
        report=self.command("lower").stdout
        self.assertIn(b", packed list result, statically unique result owner",report)
        self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_packed>",listing)

    def test_owned_scalar_list_layout_and_copy_on_write(self):
        self.source("""
scan(int n) {
    xs = [i for i in 1..n]
    saved = copy(xs)
    xs[0] = 99
    xs.append(7)
    total = 0
    for x in saved { total += x }
    print(xs[0], saved[0], xs.len(), saved.len(), total, xs[-1])
}
scan(5)
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                for helper in (b"rt_new_unique_packed", b"rt_push_unique_packed", b"rt_clone_unique_packed", b"rt_release_unique_packed_frame"):
                    self.assertIn(b"<" + helper + b">", listing)
                for helper in (b"rt_new_packed", b"rt_clone_packed", b"rt_copy_packed", b"rt_set_packed"):
                    self.assertNotIn(b"<" + helper + b">", listing)
                self.assertNotRegex(listing, rb"<rt_(?:list|push_bits|set_bits)>")
                if level < 4:
                    self.assertEqual(self.command("run", target).stdout, b"99 1 6 5 15 7\n")
                image = (self.work / "main").read_bytes()
                self.command("build", target, "-j4")
                self.assertEqual((self.work / "main").read_bytes(), image)
        self.source("""
scan(int n) {
    xs = [i for i in 1..n]
    saved = xs[:]
    xs[0] = 99
    print(xs[0], saved[-1])
}
scan(5)
""")
        self.assertEqual(self.command("run").stdout, b'99 5\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_new_unique_packed>", listing)
        self.assertIn(b"<rt_snapshot_unique_span>", listing)
        self.assertNotIn(b"<rt_view_packed>", listing)
        self.assertNotIn(b"<rt_view_words>", listing)

    def test_compact_contiguous_slice_layout_nested_copy_and_cow(self):
        self.source("""
scan(int n, int lo, int hi) {
    xs = [i for i in 1..n]
    saved = xs[lo:hi]
    nested = saved[1:]
    copied = nested
    xs[2] = 99
    xs.append(7)
    prefetch(saved)
    prefetch(copied[0])
    total = 0
    for item in copied { total += item }
    print(xs[2], xs[-1], saved, nested, copied[0], copied[-1], copied.len(), total, saved.sum())
}
scan(8, 1, 6)
""")
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for symbol in (b"rt_snapshot_unique_span", b"rt_view_borrowed_words", b"rt_print_packed_i32", b"rt_sum_packed_i32", b"rt_new_unique_packed"):
                self.assertIn(b"<" + symbol + b">", asm)
            self.assertNotIn(b"<rt_view_words>", asm)
            self.assertIn(b"16-byte statically selected independent scalar snapshot", self.command("lower", target).stdout)
            if level <= 3:
                self.assertEqual(self.command("run", target).stdout, b"99 7 [2, 3, 4, 5, 6] [3, 4, 5, 6] 3 6 4 18 20\n")
            image = (self.work / "main").read_bytes()
            self.command("build", target, "-j4")
            self.assertEqual((self.work / "main").read_bytes(), image)

    def test_compact_slice_bounds_empty_and_failure(self):
        self.source("""
scan(int n, int lo, int hi) {
    xs = [i for i in 1..n]
    match xs[lo:hi] { ok(v) => print(v, v.len()) panic(e) => print(e) }
    print(xs[-20:-1], xs[20:], xs[2:4])
}
scan(5, 2, 20)
scan(5, -3, 2)
""")
        self.assertEqual(self.command("run").stdout, b"[3, 4, 5] 3\n[1, 2, 3, 4] [] [3, 4]\nOutOfBounds\n[1, 2, 3, 4] [] [3, 4]\n")
        self.assertIn(b"<rt_view_borrowed_words>", self.command("build", "--asm", "--no-cache").stdout)

    def test_contiguous_slice_in_stack_base_pinned_frame(self):
        self.source("""
scan(int n, int lo, int hi) {
    ebx int keep = lo + hi
    xs = [i for i in 1..n]
    saved = xs[lo:hi]
    print(saved[0], saved[-1], saved.len(), saved.sum(), keep)
}
scan(8, 1, 6)
""")
        self.assertEqual(self.command("run").stdout, b"2 6 5 20 7\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_words>",listing)
        self.assertNotIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertIn(b"<rt_sum_packed_i32>", listing)

    def test_local_scalar_snapshot_inside_unrelated_task_and_allocator_contexts(self):
        local="""
noinline local(int n) {
    xs=[i for i in 1..n]
    v=xs[1:]
    xs[1]=99
    return xs[1],v.sum()
}
"""
        for source,expected in (
            (local+"""worker(int n) { assert n==5 }
apply (sched = Scheduler()) {
    spawn worker(5)
    print(local(5))
}
""","(99, 14)\n"),
            (local+"""apply (alloc = pool(4KiB)) { print(local(5)) }
apply (alloc = arena) { print(local(6)) }
""","(99, 14)\n(99, 20)\n")):
            self.output(source,expected)
            listing=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_snapshot_unique_span>",listing)
            self.assertIn(b"<rt_new_unique_packed>",listing)
            self.assertNotIn(b"<rt_view_packed>",listing)
            self.assertNotIn(b"<rt_view_words>",listing)

    def test_scalar_snapshot_borrows_under_multiple_register_pins(self):
        self.source("""
noinline scan(int n,int lo) heap(48KiB) {
    temp0 int a = lo + 1
    temp1 int b = lo + 2
    r9d int c = lo + 3
    ebx int d = lo + 4
    xs=[i for i in 1..n]
    v=xs[lo:]
    print(v.len(),v[0],v[-1],a,b,c,d)
}
scan(8192,2)
""")
        expected=b"8190 3 8192 3 4 5 6\n"
        for level in (1,2,3,4):
            target=f"--target=v{level}"
            listing=self.command("build",target,"--asm","--no-cache").stdout
            self.assertIn(b"<rt_view_borrowed_words>",listing)
            self.assertNotIn(b"<rt_snapshot_unique_span>",listing)
            self.assertNotIn(b"<rt_view_packed>",listing)
            if level < 4:
                self.assertEqual(self.command("run",target).stdout,expected)

    def test_slice_reductions_keep_typed_contiguous_span(self):
        self.source("""
scan(int n) {
    list(wrap int8) values = [(wrap int8)x for x in 1..n]
    part = values[1:n-1]
    print(part.sum())
    list(int8) checked = [100, 100, 1]
    small = checked[:2]
    match small.sum() { ok(v) => print(v) panic(p) => print(p) }
    list(float) real = [0.5, 1.25, -0.5, 2.0]
    print(real[1:3].sum(), real[1:3])
}
scan(1000)
""")
        modular = (sum(range(2, 1000)) + 128) % 256 - 128
        self.assertEqual(self.command("run").stdout, f"{modular}\nIntegerOverflow\n0.75 [1.25, -0.5]\n".encode())
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_words>", listing)
        self.assertRegex(listing, rb"<rt_(?:wrap|narrow)_packed8>")
        self.assertNotIn(b"<rt_sum_packed_i8>", listing)
        self.assertIn(b"inline proven extent", self.command("lower").stdout)
        self.assertIn(b"<rt_sum_packed_f32>", listing)

    def test_static_strided_slices_keep_typed_layout(self):
        self.source("""
scan(int n) {
    xs = [i for i in 1..n]
    every = xs[1:11]
    reversed = every[:]
    nested = reversed[1:4]
    xs[3] = 99
    prefetch(reversed)
    prefetch(nested[0])
    total = 0
    for v in nested { total += v }
    print(xs[3], every, reversed, nested, nested[0], nested[-1], total, nested.sum())
}
scan(12)
""")
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for name in (b"rt_snapshot_unique_span", b"rt_print_packed_i32", b"rt_sum_packed_i32"):
                self.assertIn(b"<" + name + b">", asm)
            self.assertNotIn(b"<rt_view_words>", asm)
            self.assertIn(b"16-byte statically selected independent scalar snapshot", self.command("lower", target).stdout)
            if level <= 3:
                self.assertEqual(self.command("run", target).stdout, b'99 [2, 3, 4, 5, 6, 7, 8, 9, 10, 11] [2, 3, 4, 5, 6, 7, 8, 9, 10, 11] [3, 4, 5] 3 5 12 12\n')
            image = (self.work / "main").read_bytes()
            self.command("build", target, "-j4")
            self.assertEqual((self.work / "main").read_bytes(), image)

    def test_static_strided_reductions_and_empty_views(self):
        self.source("""
scan(int n) {
    list(wrap int8) xs = [(wrap int8)x for x in 1..n]
    print(xs[1:].sum(), xs[20:20], xs[:].len())
    list(int8) checked = [100, 1, 100, 1]
    match checked[:].sum() { ok(v) => print(v) panic(p) => print(p) }
    list(float) reals = [1.25, 2.5, -0.5, 4.0]
    print(reals[:], reals[:].sum())
}
scan(1000)
""")
        modular = (sum(range(2, 1001)) + 128) % 256 - 128
        self.assertEqual(self.command("run").stdout, f"{modular} [] 1000\nIntegerOverflow\n[1.25, 2.5, -0.5, 4.0] 7.25\n".encode())
        asm = self.command("build", "--asm", "--no-cache").stdout
        for name in (b"rt_wrap_packed8", b"rt_sum_packed_f32"):
            self.assertIn(b"<" + name + b">", asm)
        self.assertNotIn(b"<rt_sum_packed_i8>", asm)
        self.assertIn(b"inline proven extent (4 elements)", self.command("lower").stdout)

    def test_packed_frame_without_duties_omits_cleanup_runtime(self):
        self.output("""
scan(int n) {
    xs = [i for i in 1..n]
    values = xs[1:]
    print(values.sum())
}
scan(8)
""", '35\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_leave_empty>", asm)
        self.assertIn(b"<rt_release_unique_packed_frame>", asm)
        self.assertNotIn(b"\ncleanup_entry:", asm)

    def test_slice_rebinding_and_mutation_use_static_snapshot(self):
        self.output("""
scan(int n, bool use_two) {
    xs = [i for i in 1..n]
    v = xs[1:]
    if !use_two { v = xs[:3] }
    print(v)
}
scan(7, true)
scan(7, false)
""", '[2, 3, 4, 5, 6, 7]\n[1, 2, 3]\n')
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"<rt_snapshot_unique_span>", asm)
        self.assertNotIn(b"<rt_view_packed>", asm)
        self.assertNotIn(b"<rt_view_words>", asm)
        self.output("""
scan(int n) {
    xs = [i for i in 1..n]
    part = xs[1:]
    part[0] = 99
    print(xs, part)
}
scan(5)
""", "[1, 2, 3, 4, 5] [99, 3, 4, 5]\n")
        asm = self.command("build", "--asm").stdout
        self.assertNotIn(b"<rt_view_words>", asm)
        self.assertIn(b"<rt_snapshot_unique_span>", asm)
        self.assertNotIn(b"<rt_set_slice>", asm)

    def test_static_stride_selection_matches_clean_after_edit(self):
        source = """
scan(int n) {
    xs = [i for i in 1..n]
    part = xs[1:STOP]
    print(part, part.sum())
}
scan(10)
"""
        for stop, expected, helper in (
            ("9", b"[2, 3, 4, 5, 6, 7, 8, 9] 44\n", b"rt_view_borrowed_words"),
            ("5", b"[2, 3, 4, 5] 14\n", b"rt_view_borrowed_words"),
            ("3", b"[2, 3] 5\n", b"rt_view_borrowed_words"),
        ):
            self.source(source.replace("STOP", stop))
            listing = self.command("build", "--asm", "-j4").stdout
            self.assertIn(b"<" + helper + b">", listing)
            self.assertEqual(self.command("run").stdout, expected)
            warm = (self.work / "main").read_bytes()
            self.command("build", "--no-cache", "-j1")
            self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_negative_static_stride_and_nested_reverse(self):
        self.output("""
scan(int n) {
    xs = [i for i in 1..n]
    backwards = xs[1:-1]
    reverse = backwards[1:4]
    print(backwards, reverse, reverse[0], reverse[-1], reverse.sum())
}
scan(12)
""", '[2, 3, 4, 5, 6, 7, 8, 9, 10, 11] [3, 4, 5] 3 5 12\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_words>", listing)
        self.assertNotIn(b"<rt_snapshot_unique_span>", listing)
        self.assertNotIn(b"<rt_view_slice>", listing)
        self.output("""
scan(int n) {
    xs = [i for i in 1..n]
    reversed = xs[:]
    forward = reversed[:]
    forward[0] = 99
    print(xs, forward)
}
scan(3)
""", "[1, 2, 3] [99, 2, 3]\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_view_words>", listing)
        self.assertNotIn(b"<rt_set_slice>", listing)
        self.assertIn(b"<rt_snapshot_unique_span>", listing)
        self.assertIn(b"native indexed store, statically unique owner",self.command("lower").stdout)

    def test_nested_scalar_snapshots_prove_the_original_owner(self):
        self.source("""
noinline borrow(int n,int start) {
    xs=[i for i in 1..n]
    a=xs[start:]
    b=a[1:]
    c=b[:2]
    print(c)
    print(xs)
}
noinline source_write(int n,int start) {
    xs=[i for i in 1..n]
    a=xs[start:]
    b=a[1:]
    xs[0]=99
    print(b)
}
noinline parent_write(int n,int start) {
    xs=[i for i in 1..n]
    a=xs[start:]
    b=a[:]
    a[0]=99
    print(b)
    print(a)
    print(xs)
}
borrow(6,1)
source_write(6,2)
parent_write(6,2)
""")
        expected=b"[3, 4]\n[1, 2, 3, 4, 5, 6]\n[4, 5, 6]\n[3, 4, 5, 6]\n[99, 4, 5, 6]\n[1, 2, 3, 4, 5, 6]\n"
        for level in (1,2,3,4):
            target=f"--target=v{level}"
            report=self.command("lower",target).stdout
            self.assertEqual(report.count(b"statically selected borrowed scalar snapshot"),4)
            self.assertEqual(report.count(b"statically selected independent scalar snapshot"),3)
            listing=self.command("build",target,"--asm","--no-cache").stdout
            self.assertIn(b"<rt_view_borrowed_words>",listing)
            self.assertIn(b"<rt_snapshot_unique_span>",listing)
            for helper in (b"<rt_view_packed>",b"<rt_view_slice>",b"<rt_move_view_slice>",
                           b"<rt_drop_slice>",b"<rt_copy_packed>",b"<rt_set_slice>"):
                self.assertNotIn(helper,listing)
            image=(self.work/"main").read_bytes()
            self.command("build",target,"-j4")
            self.assertEqual(image,(self.work/"main").read_bytes())
            if level<4:
                self.assertEqual(self.command("run",target).stdout,expected)

    def test_nested_slice_loans_use_only_required_heap_storage(self):
        self.source("""
noinline scan(int n) heap(48KiB) {
    xs=[i for i in 1..n]
    a=xs[1:]
    b=a[1:]
    c=b[1:]
    print(c.len(),c[0],c[-1])
}
scan(8192)
""")
        self.assertEqual(self.command("run").stdout,b"8189 4 8192\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"statically selected borrowed scalar snapshot"),3)
        self.assertNotIn(b"statically selected independent scalar snapshot",report)
        self.source("""
noinline scan(int n) heap(128KiB) {
    xs=[i for i in 1..n]
    a=xs[1:]
    b=a[1:]
    copied=b
    xs[2]=99
    print(xs[2],a[1],copied[0],copied[-1])
}
scan(8192)
""")
        self.assertEqual(self.command("run").stdout,b"99 3 3 8192\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"statically selected independent scalar snapshot"),1)
        self.assertEqual(report.count(b"statically selected borrowed scalar snapshot"),1)

    def test_dynamic_slice_layout_nested_reads_and_reductions(self):
        self.source("""
scan(int n, int step) {
    xs = [i for i in 1..n]
    saved = xs[step:]
    reversed = saved[1:]
    nested = reversed[:3]
    xs[0] = 99
    prefetch(nested)
    prefetch(nested[0])
    total = 0
    for item in nested { total += item }
    print(xs[0], saved, reversed, nested, nested[-1], nested.len(), total, nested.sum())
}
scan(12, 3)
""")
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            listing = self.command("build", "--asm", "--no-cache", target).stdout
            self.assertIn(b"<rt_snapshot_unique_span>", listing)
            self.assertNotIn(b"<rt_view_slice>", listing)
            self.assertIn(b"<rt_print_packed_i32>", listing)
            self.assertIn(b"<rt_sum_packed_i32>", listing)
            self.assertIn(b"16-byte statically selected independent scalar snapshot", self.command("lower", target).stdout)
            self.assertNotIn(b"<rt_view_words>", listing)
            if level <= 3:
                self.assertEqual(self.command("run", target).stdout, b"99 [4, 5, 6, 7, 8, 9, 10, 11, 12] [5, 6, 7, 8, 9, 10, 11, 12] [5, 6, 7] 7 3 18 18\n")
            image = (self.work / "main").read_bytes()
            self.command("build", target, "-j4")
            self.assertEqual((self.work / "main").read_bytes(), image)

    def test_dynamic_slice_step_failures_and_single_element(self):
        self.source("""
scan(int n, int64 step) {
    xs = [i for i in 1..n]
    match xs[step:] { ok(v) => print(v, v.len(), v.sum()) panic(e) => print(e) }
}
scan(5, 2)
scan(5, 0)
scan(5, -2)
scan(5, 9223372036854775807)
scan(0, 3)
""")
        self.assertEqual(self.command("run").stdout, b'[3, 4, 5] 3 12\n[1, 2, 3, 4, 5] 5 15\nOutOfBounds\n[] 0 0\n[] 0 0\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_take_unique_range>", asm)
        self.assertNotIn(b"<rt_view_packed>", asm)

    def test_snapshot_lifetime_follows_backedges_and_branches(self):
        for source, expected, helper in (
            ("""n=read_int(stdin)
xs=[1,2,3,4]
int64 total=0
for i in 0..n {
    v=xs[1:]
    total+=(int64)v[0]
    xs[1]=i
}
print(total,xs[1])
""", b"8 4\n", b"<rt_view_borrowed_words>"),
            ("""n=read_int(stdin)
xs=[1,2,3,4]
int64 total=0
for i in 0..n {
    v=xs[1:]
    xs[1]=i
    total+=(int64)v[0]
}
print(total,xs[1])
""", b"8 4\n", b"<rt_snapshot_unique_span>"),
            ("""n=read_int(stdin)
xs=[1,2,3,4]
v=xs[:]
if n>0 {xs[1]=7}
print(v,xs)
""", b"[1, 2, 3, 4] [1, 7, 3, 4]\n", b"<rt_snapshot_unique_span>"),
            ("""n=read_int(stdin)
xs=[1,2,3,4]
list(int) v=[]
if n>0 {v=xs[1:]} else {v=xs[:2]}
print(v)
print(xs[0])
""", b"[2, 3, 4]\n1\n", b"<rt_snapshot_unique_span>"),
        ):
            self.source(source)
            self.assertEqual(self.command("run", stdin=b"4\n").stdout, expected)
            asm = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(helper, asm)
            for legacy in (b"<rt_view_packed>", b"<rt_copy_packed>", b"<rt_set_slice>"):
                self.assertNotIn(legacy, asm)

    def test_snapshot_rebindings_keep_length_and_payload_authoritative(self):
        self.source("""
n=read_int(stdin)
list(int) xs=[1,2,3,4]
v=xs[:2]
v[0]=9
v=xs[:2]
for i in 0..n {
    xs[0]=n
    xs[1]=7
    v.append(6)
}
print(v.len(),v,xs)
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"3\n").stdout,
                             b"6 [1, 2, 6, 6, 6, 6] [3, 7, 3, 4]\n")
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertIn(b"<rt_snapshot_unique_span>", asm)
            self.assertNotIn(b"<rt_push_slice>", asm)
        self.source("""
n=read_int(stdin)
xs=[1,2,3,4]
v=xs[:2]
v=xs[:]
for i in 0..n {v.append(6)}
print(v.len(),v)
""")
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"5 [1, 2, 3, 4, 6]\n")

    def test_fixed_array_snapshot_uses_native_inline_source(self):
        for source, expected, helper in (
            ("""n=read_int(stdin)
int xs[4]=[1,2,3,4]
v=xs[n:]
print(v)
""", b"[2, 3, 4]\n", b"<rt_view_borrowed_words>"),
            ("""n=read_int(stdin)
int xs[4]=[1,2,3,4]
v=xs[n:]
xs[1]=7
print(v,xs[1])
""", b"[2, 3, 4] 7\n", b"<rt_snapshot_unique_span>"),
        ):
            self.source(source)
            self.assertEqual(self.command("run", stdin=b"1\n").stdout, expected)
            asm = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(helper, asm)
            self.assertNotIn(b"<rt_array>", asm)
            self.assertNotIn(b"<rt_view_packed>", asm)
            self.assertIn(b"descriptor-free frame", self.command("lower").stdout)

    def test_local_scalar_snapshot_lifetime_and_cached_layout(self):
        self.source("""
n=read_int(stdin)
xs=[1,2,3,4]
v=xs[n:]
print(v)
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"1\n").stdout, b"[2, 3, 4]\n")
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertIn(b"<rt_view_borrowed_words>", asm)
            for legacy in (b"<rt_snapshot_unique_span>", b"<rt_view_packed>", b"<rt_copy_packed>", b"<rt_drop_slice>"):
                self.assertNotIn(legacy, asm)
        self.source("""
noinline pick(int n) {
    xs=[1,2,3,4]
    v=xs[n:]
    xs[1]=6
    return v[0]+xs[1]
}
n=read_int(stdin)
print(pick(n))
""")
        self.command("build")
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"8\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>", asm)
        self.assertNotIn(b"<rt_view_packed>", asm)
        source = self.path.read_text().replace("print(pick(n))", "print(pick(n)+1)")
        self.source(source)
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual((self.work / "main").read_bytes(), cached)
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"9\n")

    def test_dynamic_slice_mutation_preserves_snapshot(self):
        self.output("""
scan(int n, int step) {
    xs = [i for i in 1..n]
    saved = xs[step:]
    saved[0] = 99
    saved.append(7)
    print(xs, saved)
}
scan(5, 2)
""", '[1, 2, 3, 4, 5] [99, 4, 5, 7]\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_view_words>", asm)
        self.assertIn(b"<rt_snapshot_unique_span>", asm)
        self.assertIn(b"<rt_push_unique_packed>", asm)
        self.assertNotIn(b"<rt_set_slice>", asm)
        self.assertNotIn(b"<rt_push_slice>", asm)

    def test_dynamic_slice_rebinding_and_contiguous_writeback(self):
        self.source("""
scan(int n, int step) {
    xs = [i for i in 1..n]
    v = xs
    v = v[step:]
    v[0] = 99
    v.append(7)
    print(xs, v)
    v = [i for i in 1..3]
    v.append(8)
    print(v)
}
scan(5, 1)
scan(5, 2)
""")
        self.assertEqual(self.command("run").stdout, b'[1, 2, 3, 4, 5] [99, 3, 4, 5, 7]\n[1, 2, 3, 8]\n[1, 2, 3, 4, 5] [99, 4, 5, 7]\n[1, 2, 3, 8]\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_new_unique_packed>", asm)
        self.assertIn(b"<rt_snapshot_unique_span>", asm)
        for name in (b"rt_new_slice", b"rt_copy_slice", b"rt_move_view_slice", b"rt_set_slice", b"rt_view_words"):
            self.assertNotIn(b"<"+name+b">", asm)

    def test_scalar_list_search_uses_typed_cells_and_signed_strides(self):
        self.source("""
scan(int n, int step, int needle) {
    xs = [i % 7 for i in 1..n]
    a = xs[1:]
    b = xs[:-1]
    c = xs[step:]
    print(xs.index(needle) ?? -1, xs.count(needle), needle in xs, needle not in xs)
    print(a.index(needle) ?? -1, a.count(needle), needle in a, needle not in a)
    print(b.index(needle) ?? -1, b.count(needle), needle in b, needle not in b)
    print(c.index(needle) ?? -1, c.count(needle), needle in c, needle not in c)
}
scan(12, 3, 3)
scan(12, 2, 9)
scan(0, 2, 0)
""")
        expected = []
        for n, step, needle in ((12, 3, 3), (12, 2, 9), (0, 2, 0)):
            xs = [i % 7 for i in range(1, n + 1)]
            for seq in (xs, xs[1:], xs[:-1], xs[step:]):
                expected.append(f"{seq.index(needle) if needle in seq else -1} {seq.count(needle)} "
                                f"{str(needle in seq).lower()} {str(needle not in seq).lower()}")
        output = ("\n".join(expected) + "\n").encode()
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for helper in (b"rt_index_packed_i32", b"rt_count_packed_i32",
                           b"rt_index_packed_i32", b"rt_count_packed_i32"):
                self.assertIn(b"<" + helper + b">", asm)
            for legacy in (b"rt_find_number", b"rt_count_number", b"rt_compare_numbers"):
                self.assertNotIn(b"<" + legacy + b">", asm)
            if level < 4:
                self.assertEqual(self.command("run", target).stdout, output)

    def test_scalar_list_search_float_nan_zero_and_bool(self):
        self.output("""
scan(double x) {
    xs = [-0.0, 0.0, x, 1.0]
    ys = xs[:]
    print(xs.index(0.0) ?? -1, xs.count(0.0), x in xs, x not in xs)
    print(ys.index(0.0) ?? -1, ys.count(0.0), x in ys, x not in ys)
}
zero = 0.0
scan(zero / zero)
values = [true, false, true]
print(values.index(false) ?? -1, values.count(true), false in values, false not in values)
""", '0 2 false true\n0 2 false true\n1 2 true false\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_count_packed_f64>", asm)
        self.assertIn(b"<rt_index_packed_f64>", asm)
        self.assertIn(b"<rt_count_packed_bool>", asm)

    def test_scalar_search_comparison_extrema_in_aggregate_fields(self):
        self.source("""
struct Bag { list(int8) xs; list(double) ys }
noinline inspect(Bag b,int8 needle,Bag other) {
    print(b.xs.min() ?? -99,b.xs.max() ?? -99,b.xs.index(needle) ?? -1,b.xs.count(needle))
    print(needle in b.xs,needle not in b.xs,b.xs==other.xs,b.xs!=other.xs)
    print(b.ys.min() ?? 0.0,b.ys.max() ?? 0.0)
}
noinline check(int n) {
    Bag a=Bag([(int8)i for i in 1..n],[1.5,-2.25])
    Bag b=Bag([(int8)1,(int8)5],[])
    inspect(a,(int8)2,b)
    inspect(b,(int8)3,a)
}
check(3)
check(0)
""")
        expected=(b"1 3 1 1\ntrue false false true\n-2.25 1.5\n"
                  b"1 5 -1 0\nfalse true false true\n0.0 0.0\n"
                  b"-99 -99 -1 0\nfalse true false true\n-2.25 1.5\n"
                  b"1 5 -1 0\nfalse true false true\n0.0 0.0\n")
        for target in ("v1","v2","v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run","--target="+target).stdout,expected)
                listing=self.command("build","--target="+target,"--asm","--no-cache").stdout
                for helper in (b"rt_compare_cc_i8",b"rt_index_packed_i8",b"rt_count_packed_i8",b"rt_extreme_packed_i8",b"rt_extreme_packed_f64"):
                    self.assertIn(b"<"+helper+b">",listing)
                for helper in (b"rt_compare_numbers",b"rt_extreme",b"rt_find_number",b"rt_count_number"):
                    self.assertNotIn(b"<"+helper+b">",listing)

    def test_scalar_list_extrema_and_absent_views(self):
        self.output("""
scan(int n, int step) {
    xs = [i % 7 - 3 for i in 1..n]
    part = xs[step:]
    reverse = part[1:]
    print(xs.min() ?? 99, xs.max() ?? 99, reverse.min() ?? 99, reverse.max() ?? 99)
}
scan(12, 3)
scan(0, 2)
""", '-3 3 -3 3\n99 99 99 99\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_extreme_packed_i32>", asm)
        self.assertIn(b"<rt_extreme_packed_i32>", asm)
        self.assertNotIn(b"<rt_extreme>", asm)

    def test_packed_collection_helpers_preserve_computed_scalar_arguments(self):
        self.source("""
work(int n) {
    xs=[n,n+1,n+2]
    xs.insert(n&1,n*3)
    print(xs)
    item = xs.remove(n&1)
    print(item,xs)
    rev=xs[:]
    print(xs.count(xs[1]),xs.index(xs[2]) ?? -1,xs[0] in xs,
          rev.count(rev[0]),rev.index(rev[1]) ?? -1,rev[2] in rev)
}
work(3)
""")
        expected=b"[3, 9, 4, 5]\n9 [3, 4, 5]\n1 2 true 1 1 true\n"
        for version in ("v1","v2","v3"):
            self.assertEqual(self.command("run","--target="+version).stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_insert_unique_packed>",asm)
        self.assertIn(b"<rt_count_packed_i32>",asm)
        self.assertIn(b"<rt_count_packed_i32>",asm)

    def test_scalar_list_insert_remove_reverse_pop_typed_homes(self):
        self.source("""
scan(int n, int step) {
    saved = [i for i in 1..n]
    xs = copy(saved)
    xs.insert(1, 99)
    x = xs.remove(-2)
    y = xs.pop()
    xs.reverse()
    unit = saved[1:5]
    unit.insert(-1, 77)
    u = unit.remove(0)
    v = unit.pop()
    unit.reverse()
    spaced = saved[step:]
    spaced.insert(0, 88)
    w = spaced.remove(-1)
    z = spaced.pop()
    spaced.reverse()
    print(saved, xs, x, y)
    print(unit, u, v)
    print(spaced, w, z)
}
scan(6, 2)
scan(6, 3)
""")
        expected = []
        for step in (2, 3):
            saved = list(range(1, 7))
            xs = saved.copy()
            xs.insert(1, 99)
            x, y = xs.pop(-2), xs.pop()
            xs.reverse()
            unit = saved[1:5]
            unit.insert(-1, 77)
            u, v = unit.pop(0), unit.pop()
            unit.reverse()
            spaced = saved[step:]
            spaced.insert(0, 88)
            w, z = spaced.pop(-1), spaced.pop()
            spaced.reverse()
            expected.extend((f"{saved} {xs} {x} {y}", f"{unit} {u} {v}", f"{spaced} {w} {z}"))
        output = ("\n".join(expected) + "\n").encode()
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for op in ("insert", "remove", "pop", "reverse"):
                home = "packed" if op == "pop" else "unique_packed"
                self.assertIn(f"<rt_{op}_{home}>".encode(), asm)
                self.assertNotIn(f"<rt_{op}_slice>".encode(), asm)
            self.assertIn(b"<rt_snapshot_unique_span>", asm)
            if level < 4:
                self.assertEqual(self.command("run", target).stdout, output)

    def test_scalar_list_comparison_uses_typed_layout_pairs(self):
        self.source("""
scan(int step) {
    root = [1, 2, 3, 4, 5, 6]
    a = copy(root)
    unit = root[1:5]
    spaced = root[step:]
    print(root == a, root != unit, unit != root, root == spaced, spaced != root)
    print(unit == spaced, spaced != unit, root != spaced, unit != spaced)
}
scan(2)
scan(3)
""")
        expected = []
        root = [1, 2, 3, 4, 5, 6]
        unit = root[1:5]
        for step in (2, 3):
            spaced = root[step:]
            expected.append(" ".join(str(x).lower() for x in (True, root != unit, unit != root, root == spaced, spaced != root)))
            expected.append(" ".join(str(x).lower() for x in (unit == spaced, spaced != unit, root != spaced, unit != spaced)))
        output = ("\n".join(expected) + "\n").encode()
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for pair in ("pp", "cc"):
                self.assertIn(f"<rt_compare_{pair}_i32>".encode(), asm)
            for pair in ("pv", "vp", "vv"):
                self.assertNotIn(f"<rt_compare_{pair}_i32>".encode(), asm)
            self.assertNotIn(b"<rt_compare_numbers>", asm)
            if level < 4:
                self.assertEqual(self.command("run", target).stdout, output)

    def test_scalar_list_extend_and_sort_typed_homes(self):
        self.source("""
scan(int step) {
    root = [7, 3, 2, 5, 4, 1, 6]
    a = copy(root)
    a.extend(root[1:4])
    a.sort()
    unit = root[1:5]
    unit.extend(root)
    unit.sort()
    spaced = root[step:]
    spaced.extend(spaced)
    spaced.sort(reverse=true)
    print(root, a, unit, spaced)
}
scan(2)
scan(3)
""")
        root = [7, 3, 2, 5, 4, 1, 6]
        expected = []
        for step in (2, 3):
            expected.append(f"{root} {sorted(root + root[1:4])} {sorted(root[1:5] + root)} "
                            f"{sorted(root[step:] * 2, reverse=True)}")
        output = ("\n".join(expected) + "\n").encode()
        self.assertEqual(self.command("run", "--check-principal", "scan").stdout, output)
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for helper in (b"rt_extend_unique_packed_span", b"rt_extend_unique_packed_list",
                           b"rt_sort_unique_packed32", b"rt_snapshot_unique_span"):
                self.assertIn(b"<" + helper + b">", asm)
            for helper in (b"rt_extend_packed_view", b"rt_extend_slice_list",
                           b"rt_extend_packed_list", b"rt_view_packed", b"rt_sort_slice32"):
                self.assertNotIn(b"<" + helper + b">", asm)
            if level < 4:
                self.assertEqual(self.command("run", target).stdout, output)

    def test_scalar_list_extension_borrows_only_disjoint_storage(self):
        self.source("""
noinline scan(int n) {
    xs=[i for i in 1..n]
    ys=[90,91]
    ys.extend(xs[1:])
    print(ys,xs)
    xs.extend(xs[1:])
    print(xs)
}
scan(5)
""")
        expected=b"[90, 91, 2, 3, 4, 5] [1, 2, 3, 4, 5]\n[1, 2, 3, 4, 5, 2, 3, 4, 5]\n"
        for level in (1,2,3,4):
            target=f"--target=v{level}"
            report=self.command("lower",target).stdout
            self.assertEqual(report.count(b"statically selected borrowed scalar snapshot"),1)
            self.assertEqual(report.count(b"statically selected independent scalar snapshot"),1)
            listing=self.command("build",target,"--asm","--no-cache").stdout
            self.assertIn(b"<rt_extend_unique_packed_span>",listing)
            self.assertIn(b"<rt_extend_unique_packed_list>",listing)
            self.assertNotIn(b"<rt_extend_packed_list>",listing)
            if level < 4:
                self.assertEqual(self.command("run",target).stdout,expected)

    def test_scalar_list_mutation_errors_preserve_source(self):
        self.output("""
scan(int step) {
    saved = [1, 2, 3, 4, 5]
    a = saved[:]
    match a.insert(-10, 7) { panic(p) => print(p) }
    match a.remove(10) { panic(p) => print(p) }
    print(saved, a)
    list(int) empty = []
    match empty.pop() { panic(p) => print(p) }
    empty.reverse()
    print(empty)
}
scan(2)
""", 'OutOfBounds\nOutOfBounds\n[1, 2, 3, 4, 5] [1, 2, 3, 4, 5]\nOutOfBounds\n[]\n')

    def test_scalar_list_search_dynamic_span_and_generic_mutation_fallback(self):
        source = """
scan(list(int) xs, int needle) {
    print(xs.index(needle) ?? -1, xs.count(needle), needle in xs, needle not in xs)
}
run(int n) {
    values = [1, 99, 2, 99, 2, 99, 3]
    scan(values[1:], 2)
    scan(values[1:], 4)
}
run(2)
"""
        self.output(source, '1 2 true false\n-1 0 false true\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_index_packed_i32>", asm)
        self.assertIn(b"<rt_count_packed_i32>", asm)
        self.assertNotIn(b"<rt_find_number>", asm)
        self.output(source.replace("needle not in xs)", "needle not in xs)\n    xs.append(0)"),
                    "1 2 true false\n-1 0 false true\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_index_packed_i32>", asm)
        self.assertIn(b"<rt_count_packed_i32>", asm)
        for legacy in (b"rt_find_number",b"rt_count_number",b"rt_compare_numbers"):
            self.assertNotIn(b"<"+legacy+b">",asm)

    def test_dynamic_slice_from_static_and_last_use_transfer(self):
        self.source("""
scan(int n, int step) {
    xs = [i for i in 1..n]
    first = xs[1:]
    second = first[step:]
    third = second[1:]
    print(third, third.sum())
}
scan(9, 2)
""")
        self.assertEqual(self.command("run").stdout, b'[5, 6, 7, 8, 9] 35\n')
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_words>", asm)
        self.assertNotIn(b"<rt_snapshot_unique_span>", asm)
        self.assertNotIn(b"<rt_move_view_slice>", asm)
        self.assertNotIn(b"<rt_move_view_packed>", asm)
        self.assertNotIn(b"<rt_view_words>", asm)

    def test_contiguous_slice_transfers_last_use(self):
        self.source("""
scan(int n) {
    xs = [i for i in 1..n]
    saved = xs[1:]
    nested = saved[1:]
    print(nested, nested.sum())
}
scan(6)
""")
        self.assertEqual(self.command("run").stdout, b"[3, 4, 5, 6] 18\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_words>", listing)
        self.assertNotIn(b"<rt_snapshot_unique_span>", listing)
        self.assertNotIn(b"<rt_move_view_slice>", listing)
        self.assertNotIn(b"<rt_view_words>", listing)

    def test_contiguous_slice_mutation_and_clone_stay_typed(self):
        self.source("""
scan(int n) {
    xs = [i for i in 1..n]
    saved = xs[1:]
    cloned = copy(saved)
    saved[0] = 99
    saved.append(8)
    saved[1] = 77
    saved.append(9)
    print(xs, cloned, saved, saved[-1], saved.sum())
}
scan(5)
""")
        self.assertEqual(self.command("run").stdout, b"[1, 2, 3, 4, 5] [2, 3, 4, 5] [99, 77, 4, 5, 8, 9] 9 202\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        for name in (b"rt_snapshot_unique_span", b"rt_clone_unique_packed", b"rt_push_unique_packed"):
            self.assertIn(b"<" + name + b">", asm)
        for name in (b"rt_view_words", b"rt_view_packed", b"rt_clone_slice", b"rt_set_slice", b"rt_push_slice"):
            self.assertNotIn(b"<" + name + b">", asm)

    def test_packed_sum_wrap_float_and_checked_failure(self):
        self.source("""
collect(int n) {
    list(int8) checked = []
    list(wrap int8) modular = []
    list(float) decimals = [1.25, -0.5, 2.0]
    for i in 1..n {
        checked.append((int8)i)
        modular.append((wrap int8)i)
    }
    match checked.sum() { ok(v) => print(v) panic(p) => print(p) }
    print(modular.sum(), decimals.sum())
}
collect(3)
collect(16)
collect(0)
""")
        self.assertEqual(self.command("run").stdout, b"6\n6 2.75\nIntegerOverflow\n-120 2.75\n0\n0 2.75\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_sum_packed_i8>", listing)
        self.assertIn(b"<rt_sum_packed_f32>", listing)
        self.assertRegex(listing, rb"<rt_(?:wrap|narrow)_packed8>")

    def test_scalar_slice_bounds_and_pin_preservation(self):
        self.source("""
window(list(int) values, int lo, int hi, int stride) {
    ebx int keep = lo + hi
    print(values[lo:hi], values[:], keep)
}
window([2,3,4,5,6], 1, 5, 2)
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertNotIn(b"<rt_view_borrowed_dynamic>", listing)
                self.assertIn(b"<rt_view_borrowed_contiguous32>", listing)
                self.assertNotIn(b"<rt_view_words>", listing)
                self.assertNotIn(b"<rt_view>", listing)
                if level < 4:
                    self.assertEqual(self.command("run", target).stdout, b'[3, 4, 5, 6] [2, 3, 4, 5, 6] 6\n')
        self.source("""
window(str text, int lo, int hi, int step) { print(text[lo:hi]) }
window("abcdefgh", 1, 7, 3)
""")
        self.assertEqual(self.command("run").stdout, b'bcdefg\n')
        self.assertNotIn(b"<rt_view_words>", self.command("build", "--asm", "--no-cache").stdout)
        self.source("""
window(str text, int lo, int hi, int step) { print(text[lo:hi]) }
window("abcdefgh", -1, 7, 0)
""")
        self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)

    def test_mutable_views(self):
        self.output("""
items = [0, 1, 2, 3, 4, 5, 6, 7, 8]
back = items[:]
back[-1] += 4
for x in back { x += 3 }
print(items, back)
values = [1.5, 2.25, 4.0]
values[-1] = values[-2]
for x in values { x *= 2.0 }
print(values)
list(float) single = [1.5, 2.25, 4.0]
view = single[1:]
view[0] = -1.25
view.append(7.0)
print(single, view)
""", '[0, 1, 2, 3, 4, 5, 6, 7, 8] [3, 4, 5, 6, 7, 8, 9, 10, 15]\n[3.0, 4.5, 4.5]\n[1.5, 2.25, 4.0] [-1.25, 4.0, 7.0]\n')
        self.fails("xs = [1, 2, 3]\nx = -1\nxs[x] = 0", "OutOfBounds")
        self.fails("xs = [1, 2, 3]\nxs[-4] = 0", "OutOfBounds")

    def test_append_cached_length_across_growth_and_detach(self):
        self.output("""
for seed in 1..3 {
    items = [seed, 2]
    before = items[:]
    for i in 1..50000 {
        items.append(i)
        if i % 3 == 0 { items.append(-i) }
    }
    print(items.len(), items[0], items[1], items[-1], before)
}
""", "".join(f"66668 {i} 2 50000 [{i}, 2]\n" for i in range(1, 4)))
        self.assertIn(b"cached length", self.command("lower").stdout)

    def test_append_interleaved_widths_preserve_views(self):
        for width, prefix in (("int16", -30000), ("int64", -5000000000)):
            with self.subTest(width=width):
                self.output(f"""
extend() {{
    list({width}) left = [{prefix}, -3, 8, 6]
    list(uint8) right = [9, 4, 7, 2]
    prior_left = left[:]
    prior_right = right[1:]
    temp0 int tally = 0
    for i in 1..25000 {{
        left.append(({width}) i)
        right.append((uint8) (i % 251))
        if i % 2 == 0 {{
            right.append(255)
            tally += 1
        }}
    }}
    print(left.len(), left[0], left[-1], prior_left)
    print(right.len(), right[0], right[-2], right[-1], prior_right, tally)
}}
extend()
""", f"25004 {prefix} 25000 [{prefix}, -3, 8, 6]\n37504 9 151 255 [4, 7, 2] 12500\n")
                self.assertIn(b"cached length", self.command("lower").stdout)

    def test_append_cached_length_survives_failure(self):
        self.output("""
small() heap(1024) {
    list(int) items = []
    for i in 1..2000 {
        match items.append(i) {
            err(e) => { print(e, items.len() == i - 1, items[-1] == i - 1); break }
        }
    }
}
small()
""", "OutOfMemory true true\n")

    def test_append_uncertain_layout(self):
        self.output("""
items = [0, 1, 2, 3]
for i in 1..4 {
    items.append(i)
    if i == 2 { items = items[:] }
}
print(items)
other = [1, 2]
for i in 1..4 {
    other.append(i)
    if i == 2 { print(other.pop()) }
}
print(other)
""", '[0, 1, 2, 3, 1, 2, 3, 4]\n2\n[1, 2, 1, 3, 4]\n')
        self.assertIn(b"cached length", self.command("lower").stdout)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_move_view_slice>",listing)
        self.assertNotIn(b"<rt_view_slice>",listing)

    def test_self_slice_rebind_moves_full_range_and_copies_partial_range(self):
        self.source("""
noinline scan(int n) heap(48KiB) {
    xs=[i for i in 1..n]
    for i in 1..5 { xs=xs[:] }
    print(xs.len(),xs[0],xs[-1])
}
scan(8192)
""")
        self.assertEqual(self.command("run").stdout,b"8192 1 8192\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_move_unique_packed>",listing)
        self.assertNotIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_move_view_slice>",listing)
        self.source("""
noinline scan(int n,int lo) {
    xs=[i for i in 1..n]
    for i in 1..2 { xs=xs[lo:] }
    xs.append(99)
    print(xs)
}
scan(8,2)
scan(3,5)
""")
        self.assertEqual(self.command("run").stdout,b"[5, 6, 7, 8, 99]\n[99]\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertIn(b"<rt_move_unique_packed>",listing)
        self.assertNotIn(b"<rt_move_view_slice>",listing)

    def test_checked_conversion_failure_order(self):
        self.output("""
f(int x) {
    match (uint8) x {
        ok(v) => print(v)
        panic(CastOutOfRange _) => print("out")
    }
    match floordiv(x, -1) {
        ok(v) => print(v)
        panic(IntegerOverflow _) => print("overflow")
    }
    print(x % -1)
}
f(-2147483648)
f(42)
""", "out\noverflow\n0\n42\n-42\n0\n")

    def test_cursor_boundaries_and_spills(self):
        self.output("""
keep(int x) { return x }
items = [0, 1, 2, 3, 4, 5, 6]
for x in items[:][1:] {
    if x == 2 { continue }
    print(keep(x))
}
for x in items[4:4] { print(x) }
for x in items[1:] { print(x) }
for x in items[:] { print(x) }
for b in "xcbax"[1:-1] { print(b) }
print(some x in items[:]: x == 4, every x in items[:]: x % 2 == 0)
total = 0
for a in items[1:3] {
    for b in items[:] {
        for c in items[:] {
            for d in items[4:2] { total += keep(a + b + c + d) }
        }
    }
}
print(total)
""", '1\n3\n4\n5\n6\n1\n2\n3\n4\n5\n6\n0\n1\n2\n3\n4\n5\n6\n99\n98\n97\ntrue false\n0\n')

    def test_cursor_rejects_mutation_and_nested_detach(self):
        self.output("""
original = [1, 2, 3, 4]
items = original[:]
for a in items {
    for b in items { b += 1 }
    print(a)
}
print(original, items)
forward = original[1:]
for a in forward {
    forward[1] += 5
    print(a)
}
print(forward, original)
""", '2\n4\n6\n8\n[1, 2, 3, 4] [5, 6, 7, 8]\n2\n13\n4\n[2, 18, 4] [1, 2, 3, 4]\n')
        self.source("xs = [1, 2, 3]\nfor x in xs { x += 1 }")
        self.assertNotIn(b"cursor load", self.command("lower").stdout)
        self.source("xs = [1, 2, 3]\nfor x in xs { print(x) }")
        self.assertIn(b"cursor load", self.command("lower").stdout)

    def test_register_affinity_and_exceptions(self):
        self.output("""
wrap int x = -2
wrap int y = 5
for i in 0..5 {
    x = x * 3 + x
    y = x * 2 + y
    y = select(x < y, x, y)
    x ^= y
    print(x, y)
}
count = 2147483646
for i in 0..2 {
    match count + 1 {
        ok(n) => { count = n }
        panic(e) => print(count, e)
    }
}
""", "13 -11\n0 52\n0 0\n0 0\n0 0\n0 0\n2147483647 IntegerOverflow\n2147483647 IntegerOverflow\n")

    def test_register_pressure(self):
        rng = random.Random(88103)
        operations = {"+": operator.add, "-": operator.sub, "*": operator.mul,
                      "^": operator.xor, "&": operator.and_, "|": operator.or_}
        for bits in [32, 64]:
            start = -(1 << (bits - 1))
            limit = 1 << bits
            values = {name: rng.randrange(start, start + limit) for name in "abcdefghijk"}
            names = list(values)
            program = [f"wrap int{bits} {k} = {v}" for k, v in values.items()]
            body = []
            program.append("for n in 0..15 {")
            for _ in range(32):
                a, b, c = rng.choices(names, k=3)
                x, y = rng.choices(list(operations), k=2)
                expr = f"({a} {x} {b}) {y} {c}"
                name = rng.choice([a, b, c])
                body.append((name, a, operations[x], b, operations[y], c))
                program.append(f"{name} = {expr}")
            program.append(f"print({', '.join(names)})")
            program.append("}")
            expected = []
            for _ in range(16):
                for name, a, first, b, second, c in body:
                    result = second(first(values[a], values[b]), values[c])
                    values[name] = (result - start) % limit + start
                expected.append(" ".join(str(x) for x in values.values()))
            with self.subTest(bits=bits):
                self.output("\n".join(program), "\n".join(expected) + "\n")

    @staticmethod
    def lcg(seed, n):
        total = 0
        for _ in range(n):
            seed = (seed * 1664525 + 1013904223 + 2**31) % 2**32 - 2**31
            total = (total + seed + 2**31) % 2**32 - 2**31
        return f"true {total} {total}\n{seed}\n"

    def test_immediate_encodings(self):
        rng = random.Random(729)
        for width, signed in [(32, True), (32, False), (64, True), (64, False)]:
            ty = f"wrap {'' if signed else 'u'}int{width}"
            low = -(1 << (width - 1)) if signed else 0
            high = low + (1 << width) - 1
            values = [low, high, 0, 1, 127, 128, 129, 2**31 - 1]
            if signed:
                values.extend([-1, -127, -128, -129, -(2**31)])
            if width == 64:
                values.extend([2**31, 2**32 - 1, 2**32, 2**32 + 1])
            statements = [f"check({ty} x) {{"]
            for value in values:
                rhs = str(value)
                if value > 2**63 - 1:
                    statements.append(f"{ty} bound = {value}")
                    rhs = "bound"
                statements.append(f"print(x + {value}, x - {value}, x * {value}, x ^ {value}, x < {rhs})")
            statements.append("}")
            expected = []
            for x in [low, high] + [rng.randint(low, high) for _ in range(14)]:
                statements.append(f"check({x})")
                for value in values:
                    results = (x + value, x - value, x * value, x ^ value)
                    row = [str((n - low) % (1 << width) + low) for n in results]
                    expected.append(" ".join(row + [str(x < value).lower()]))
            with self.subTest(ty=ty):
                self.output("\n".join(statements), "\n".join(expected) + "\n")

    def test_native_unique_list_result_in_counted_scalar_expansion(self):
        source="""
noinline items(int n) {
    xs=[i*3-5 for i in 0..n]
    return xs[2:]
}
noinline scan(int n) {
    xs=items(n)
    wrap int total=0
    DIRECTIVE for x in xs { total=total*31+(wrap int)x }
    return total
}
for n in 0..19 { print(scan(n)) }
"""
        expected=[]
        for n in range(20):
            total=0
            for i in range(2,n+1):
                total=(total*31+i*3-5+2**31)%2**32-2**31
            expected.append(str(total))
        output=("\n".join(expected)+"\n").encode()
        for target in ("v1","v3"):
            for directive in ("unroll(2)","unroll(4)","unroll(16)","peel(2) unroll(3)"):
                with self.subTest(target=target,directive=directive):
                    self.source(source.replace("DIRECTIVE",directive))
                    self.assertEqual(self.command("run","--target="+target).stdout,output)
                    report=self.command("lower","--target="+target).stdout
                    self.assertIn(b"statically unique result owner",report)
                    listing=self.command("build","--asm","--no-cache","--target="+target).stdout
                    self.assertIn(b"<rt_take_unique_range>",listing)
                    self.assertIn(b"<rt_drop_unique_packed>",listing)
                    self.assertNotIn(b"<rt_view_words>",listing)
                    image=(self.work/"main").read_bytes()
                    self.command("build","--target="+target)
                    self.assertEqual((self.work/"main").read_bytes(),image)

    def test_native_unique_list_result_expansion_rejects_managed_lanes(self):
        safe="""
noinline items(int n) {
    xs=[i*3-5 for i in 0..n]
    return xs[2:]
}
noinline scan(int n) {
    xs=items(n)
    wrap int total=0
    unroll(4) for x in xs { total=total*31+(wrap int)x }
    return total
}
print(scan(4),scan(9))
"""
        managed=safe.replace("total=total*31+(wrap int)x",
            "scratch=[j for j in 0..n]; total=total*31+(wrap int)(x+scratch.len()-n-1)")
        previous=None
        for source,native in ((safe,True),(managed,False),(safe,True)):
            self.source(source)
            self.assertEqual(self.command("run").stdout,b"1092 1207900300\n")
            report=self.command("lower").stdout
            self.assertEqual(b"statically unique result owner" in report,native)
            self.command("build","-j4")
            cached=(self.work/"main").read_bytes()
            self.command("build","--no-cache","-j1")
            self.assertEqual((self.work/"main").read_bytes(),cached)
            if native:
                if previous is not None: self.assertEqual(cached,previous)
                previous=cached

    def test_flat_product_local_scalar_ranges_own_independent_storage(self):
        source="""
dataclass Pair { list(int) a; list(int) b }
noinline make(int n) heap(64, static) {
    xs=[n,n+1,n+2,n+3]
    prefix=xs[:2]
    xs[0]=99
    return Pair(xs,prefix)
}
noinline relay(int n) { return make(n) }
run(int n) {
    p=relay(n)
    p.a[1]=77
    p.b[0]=88
    print(p.a,p.b)
}
run(3)
"""
        nested=source.replace("p=relay(n)","nested=[relay(n)]; p=nested[0]")
        expected=b"[99, 77, 5, 6] [88, 4]\n"
        for target in ("v1","v3"):
            previous=None
            for program,native in ((source,True),(nested,False),(source,True)):
                self.source(program)
                flags=("--target="+target,)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                report=self.command("lower",*flags).stdout
                self.assertEqual(b"flat native unique packed-list product result" in report,native)
                if native:
                    self.assertIn(b"statically selected independent scalar snapshot",report)
                listing=self.command("build","--asm","-j4",*flags).stdout
                cached=(self.work/"main").read_bytes()
                if native:
                    self.assertIn(b"<rt_snapshot_unique_span>",listing)
                    self.assertNotIn(b"<rt_view_words>",listing)
                    self.assertNotIn(b"<rt_copy_packed>",listing)
                    if previous is not None: self.assertEqual(cached,previous)
                    previous=cached
                self.command("build","--no-cache","-j1",*flags)
                self.assertEqual((self.work/"main").read_bytes(),cached)

    def test_local_returned_product_ranges_respect_allocation_ceiling(self):
        self.source("""
dataclass Pair { list(int) a; list(int) b }
noinline tight(int n) heap(32) {
    xs=[n,n+1,n+2,n+3]
    return Pair(xs[:2],xs[2:])
}
noinline enough(int n) heap(64) {
    xs=[n,n+1,n+2,n+3]
    return Pair(xs[:2],xs[2:])
}
for i in 1..3 {
    match tight(i) { ok(p) => print(p.a,p.b) err(e) => print(e) panic(e) => print(e) }
}
p=enough(9)
print(p.a,p.b)
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\nOutOfMemory\nOutOfMemory\n[9, 10] [11, 12]\n")
        self.assertIn(b"flat native unique packed-list product result",self.command("lower").stdout)

    def test_read_only_caller_product_ranges_do_not_require_allocation(self):
        self.output("""
dataclass Pair { list(int) a; list(int) b }
noinline limited(list(int) xs,int n) heap(0) {
    return Pair(xs[:n],xs[n:])
}
xs=[1,2,3,4]
match limited(xs,2) { ok(p) => print(p.a,p.b) err(e) => print(e) panic(e) => print(e) }
print(xs)
""","[1, 2] [3, 4]\n[1, 2, 3, 4]\n")

    def test_move_dead_scalar_range_preserves_static_ceiling_and_failures(self):
        self.source("""
dataclass Pair { list(int) a; list(int) b }
noinline split(int n,int start) heap(48, static) {
    xs=[n,n+1,n+2,n+3]
    return Pair(xs[:2],xs[start:])
}
match split(9,-1) { ok(p) => print(p.a,p.b) err(e) => print(e) panic(e) => print(e) }
p=split(9,2)
print(p.a,p.b)
q=split(11,4)
print(q.a,q.b)
""")
        expected=b"OutOfBounds\n[9, 10] [11, 12]\n[11, 12] []\n"
        for target in ("v1","v3"):
            with self.subTest(target=target):
                flags=("--target="+target,)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                report=self.command("lower",*flags).stdout
                self.assertIn(b"move dead scalar owner into independent range, no allocation",report)
                listing=self.command("build","--asm","--no-cache",*flags).stdout
                self.assertIn(b"<rt_take_unique_range>",listing)
                self.assertIn(b"<rt_snapshot_unique_span>",listing)
                self.assertNotIn(b"<rt_view_words>",listing)
                image=(self.work/"main").read_bytes()
                self.command("build",*flags)
                self.assertEqual((self.work/"main").read_bytes(),image)

    def test_move_dead_scalar_range_does_not_overwrite_a_live_loan(self):
        source="""
noinline tail(int n) {
    xs=[n,n+1,n+2,n+3]
    return xs[2:]
}
print(tail(3))
"""
        borrowed=source.replace("return xs[2:]","saved=xs[:2]; result=xs[2:]; print(saved); return result")
        for program,expected,native in ((source,b"[5, 6]\n",True),
                                        (borrowed,b"[3, 4]\n[5, 6]\n",False),
                                        (source,b"[5, 6]\n",True)):
            self.source(program)
            self.assertEqual(self.command("run").stdout,expected)
            report=self.command("lower").stdout
            self.assertEqual(b"move dead scalar owner into independent range" in report,native)
            if not native:
                self.assertIn(b"statically selected borrowed scalar snapshot",report)
                self.assertIn(b"statically selected independent scalar snapshot",report)
            self.command("build","-j4")
            image=(self.work/"main").read_bytes()
            self.command("build","--no-cache","-j1")
            self.assertEqual((self.work/"main").read_bytes(),image)

    def test_range_move_does_not_consume_source_across_a_backedge(self):
        self.source("""
noinline scan(int n) {
    xs=[n,n+1,n+2,n+3]
    total=0
    for i in 0..2 {
        part=xs[1:]
        part[0]=i
        total+=part[0]+part[-1]
    }
    return total
}
print(scan(1))
""")
        self.assertEqual(self.command("run").stdout,b"15\n")
        report=self.command("lower").stdout
        self.assertIn(b"statically selected independent scalar snapshot",report)
        self.assertNotIn(b"move dead scalar owner into independent range",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_take_unique_range>",listing)

    def test_bounded_list_interpolation_uses_caller_and_local_scalar_loans(self):
        source="""
noinline show(list(int) xs) heap(0, static) {
    print(f"values: {xs[1:3]}")
    print(f"empty: {xs[3:2]}")
}
show([1,2,3,4,5])
"""
        nested=source.replace('print(f"values: {xs[1:3]}")',
            'a=f"{xs[1:3]}"; print(f"values: {a}")')
        expected=b"values: [2, 3]\nempty: []\n"
        for target in ("v1","v3"):
            previous=None
            for program,native in ((source,True),(nested,True),(source,True)):
                self.source(program)
                flags=("--target="+target,)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                report=self.command("lower",*flags).stdout
                self.assertEqual(b"packed list arguments" in report,native)
                listing=self.command("build","--asm","-j4",*flags).stdout
                cached=(self.work/"main").read_bytes()
                if native:
                    self.assertEqual(report.count(b"16-byte borrowed subview, static element width 4"),2)
                    self.assertIn(b"<rt_format_native_list_fixed_plain>",listing)
                    self.assertNotIn(b"<rt_view_words>",listing)
                    self.assertNotIn(b"<rt_format_fixed_plain>",listing)
                    if program==source:
                        if previous is not None: self.assertEqual(cached,previous)
                        previous=cached
                self.command("build","--no-cache","-j1",*flags)
                self.assertEqual((self.work/"main").read_bytes(),cached)
        self.source("""
noinline show(int n) heap(64, static) {
    xs=[n,n+1,n+2,n+3]
    print(f"values: {xs[1:3]}")
    xs[1]=99
    print(xs)
}
show(1)
""")
        self.assertEqual(self.command("run").stdout,b"values: [2, 3]\n[1, 99, 3, 4]\n")
        lower=self.command("lower").stdout
        self.assertIn(b"statically selected borrowed scalar snapshot",lower)
        self.assertIn(b"native indexed store, statically unique owner",lower)

    def test_bounded_list_interpolation_length_and_dynamic_bounds(self):
        self.source("""
noinline measure(list(int) xs,int start) heap(0, static) {
    return f"{xs[start:3]}".len()
}
xs=[1,2,3,4,5]
list(int) empty=[]
print(measure(xs,0),measure(xs,1),measure(xs,2),measure(empty,0))
match measure(xs,-1) { ok(v) => print(v) panic(e) => print(e) }
""")
        self.assertEqual(self.command("run").stdout,b"9 6 3 2\nOutOfBounds\n")
        lower=self.command("lower").stdout
        self.assertIn(b"packed list arguments",lower)
        self.assertIn(b"interpolate using native packet and fixed stack buffer",lower)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_contiguous32>",listing)
        self.assertIn(b"<rt_format_native_list_fixed_plain>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.output("""
noinline show(list(int) xs) {print(f"{xs[:1000000]}")}
show([1,2,3])
""","[1, 2, 3]\n")

    def test_nested_bounded_list_interpolation_and_multiple_use_fallback(self):
        source="""
noinline show(list(int) xs) heap(0, static) {
    for i in 1..3 {
        a=f"{i}: {xs[1:3]}"
        print(f"label: {a}!")
    }
}
show([i for i in 1..5])
"""
        multiple=source.replace('print(f"label: {a}!")','print(f"label: {a}!"); print(a)')
        direct=b"label: 1: [2, 3]!\nlabel: 2: [2, 3]!\nlabel: 3: [2, 3]!\n"
        mixed=b"label: 1: [2, 3]!\n1: [2, 3]\nlabel: 2: [2, 3]!\n2: [2, 3]\nlabel: 3: [2, 3]!\n3: [2, 3]\n"
        for target in ("v1","v3"):
            previous=None
            for program,expected,native in ((source,direct,True),(multiple,mixed,False),(source,direct,True)):
                self.source(program)
                flags=("--target="+target,)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                lower=self.command("lower",*flags).stdout
                self.assertEqual(b"packed list arguments" in lower,native)
                listing=self.command("build","--asm","-j4",*flags).stdout
                image=(self.work/"main").read_bytes()
                if native:
                    self.assertEqual(lower.count(b"interpolate using native packet and fixed stack buffer"),2)
                    self.assertIn(b"<rt_format_native_list_fixed_plain>",listing)
                    self.assertIn(b"<rt_format_native_fixed_plain>",listing)
                    self.assertNotIn(b"<rt_view_words>",listing)
                    self.assertNotIn(b"<rt_format_fixed_plain>",listing)
                    if previous is not None: self.assertEqual(image,previous)
                    previous=image
                self.command("build","--no-cache","-j1",*flags)
                self.assertEqual((self.work/"main").read_bytes(),image)

    def test_native_list_format_packet_observes_independent_scalar_snapshots(self):
        self.source("""
noinline show(int n) {
    xs=[n,n+1,n+2,n+3]
    saved=xs[:]
    xs[0]=99
    print(f"old={saved[:2]}, new={xs[:2]}")
    print(saved,xs)
}
show(1)
""")
        expected=b"old=[1, 2], new=[99, 2]\n[1, 2, 3, 4] [99, 2, 3, 4]\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            lower=self.command("lower",*flags).stdout
            self.assertIn(b"statically selected independent scalar snapshot",lower)
            self.assertEqual(lower.count(b"statically selected borrowed scalar snapshot"),2)
            self.assertIn(b"native indexed store, statically unique owner",lower)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_format_native_list_fixed_plain>",listing)
            self.assertNotIn(b"<rt_view_words>",listing)

    def test_rebind_borrowed_list_parameter_across_branches_and_backedges(self):
        source = """
noinline inspect(list(int) xs, list(int) ys, int rounds, bool choose) heap(0, static) {
    let original = xs
    if choose { xs = ys[1:] }
    else { xs = xs[1:] }
    for i in 0..rounds {
        if xs.len() > 1 { xs = xs[1:] }
    }
    print(original, xs, xs.sum(), xs.len())
}
mut a=[1,2,3,4,5]
mut b=[10,20,30,40,50]
inspect(a,b,1,false)
inspect(a,b,2,true)
inspect(a,b,40,true)
a[0]=99
b[0]=88
print(a,b)
"""
        expected = (b"[1, 2, 3, 4, 5] [4, 5] 9 2\n[1, 2, 3, 4, 5] [50] 50 1\n"
                    b"[1, 2, 3, 4, 5] [50] 50 1\n[99, 2, 3, 4, 5] [88, 20, 30, 40, 50]\n")
        for target in ("v1", "v3"):
            flags = ("--target=" + target,)
            self.source(source)
            self.assertEqual(self.command("run", *flags).stdout, expected)
            report = self.command("lower", *flags).stdout
            self.assertIn(b"noinline inspect, typed argument frame ABI, packed list arguments", report)
            self.assertEqual(report.count(b"16-byte borrowed subview, static element width 4"), 3)
            listing = self.command("build", "--asm", "--no-cache", *flags).stdout
            self.assertEqual(report.count(b"inline absolute bounds"),3)
            self.assertNotIn(b"<rt_view_borrowed_contiguous32>", listing)
            self.assertNotIn(b"<rt_view_words>", listing)
            self.assertNotIn(b"<rt_copy_packed>", listing)

    def test_rebound_parameter_bounds_and_mutation_are_not_elided(self):
        self.source("""
noinline shortened(list(int) xs, int k) {
    if k < 0 { return 0 }
    if k >= xs.len() { return 0 }
    xs=xs[1:]
    return xs[k]
}
noinline empty(list(int) xs) {
    n=xs.len()
    xs=xs[:0]
    if n>0 { print(xs[0]) }
}
a=[1,2,3]
print(shortened(a,0))
match shortened(a,2) { ok(v)=>print(v) panic(e)=>print(e) }
match empty(a) { ok(_)=>assert false panic(e)=>print(e) }
print(a)
""")
        self.assertEqual(self.command("run").stdout, b"2\nOutOfBounds\nOutOfBounds\n[1, 2, 3]\n")
        report = self.command("lower").stdout
        for name in (b"shortened", b"empty"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)
        self.assertEqual(report.count(b"16-byte borrowed subview, static element width 4"), 2)
        self.source("""
noinline changed(list(int) xs) { xs=xs[1:]; xs.append(99); print(xs) }
noinline fresh(list(int) xs) { xs=[10,20]; print(xs) }
a=[1,2,3]
changed(a)
fresh(a)
print(a)
""")
        self.assertEqual(self.command("run").stdout, b"[2, 3, 99]\n[10, 20]\n[1, 2, 3]\n")
        report = self.command("lower").stdout
        for name in (b"changed", b"fresh"):
            self.assertNotIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments", report)

    def test_rebound_parameter_uses_fixed_source_extent_without_borrowed_owner(self):
        source = """
noinline read(list(int) xs, int ys[3], bool choose) heap(0, static) {
    if choose { xs=ys[:] }
    xs=xs[1:]
    print(xs,ys)
}
int ys[3]=[4,5,6]
a=[1,2,3,4]
read(a,ys,true)
read(a,ys,false)
print(a,ys)
"""
        expected = b"[5, 6] [4, 5, 6]\n[2, 3, 4] [4, 5, 6]\n[1, 2, 3, 4] [4, 5, 6]\n"
        previous = None
        for program in (source, source.replace("xs=xs[1:]", "xs=xs[:0]"), source):
            self.source(program)
            if program == source:
                self.assertEqual(self.command("run").stdout, expected)
            else:
                self.assertEqual(self.command("run").stdout,
                                 b"[] [4, 5, 6]\n[] [4, 5, 6]\n[1, 2, 3, 4] [4, 5, 6]\n")
            report = self.command("lower").stdout
            self.assertIn(b"noinline read, typed argument frame ABI, packed list arguments", report)
            self.command("build", "-j4")
            image = (self.work / "main").read_bytes()
            self.command("build", "--no-cache", "-j1")
            self.assertEqual((self.work / "main").read_bytes(), image)
            if program == source:
                if previous is not None:
                    self.assertEqual(image, previous)
                previous = image

    def test_native_fixed_heap_owner_moves_returned_range_under_one_allocation_budget(self):
        source = """
noinline make(int x,int start) heap(32, static) {
    int xs[4]=[x,x+1,x+2,x+3]
    return xs[start:]
}
noinline zeros(int n) heap(48, static) {
    int xs[8]
    xs[-1]=n
    return xs[-2:]
}
print(make(3,0),make(9,1),make(2,4),make(7,9))
match make(3,-1) { ok(v)=>print(v) panic(e)=>print(e) }
print(zeros(7),zeros(9))
mut v=make(10,1)
v[0]=77
print(v,make(10,1))
"""
        expected = (b"[3, 4, 5, 6] [10, 11, 12] [] []\nOutOfBounds\n"
                    b"[0, 7] [0, 9]\n[77, 12, 13] [11, 12, 13]\n")
        for target in ("v1", "v3"):
            self.source(source)
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            lower=self.command("lower",*flags).stdout
            self.assertEqual(lower.count(b"escaping heap storage, statically unique scalar owner"),2)
            self.assertEqual(lower.count(b"move dead scalar owner into independent range, no allocation"),2)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_array_unique_packed>",listing)
            self.assertIn(b"<rt_take_unique_range>",listing)
            self.assertNotIn(b"<rt_array>",listing)
            self.assertNotIn(b"<rt_view_words>",listing)

    def test_fixed_heap_owner_with_live_source_is_not_moved_early(self):
        source = """
noinline keep(int n) {
    let int xs[4]=[n,n+1,n+2,n+3]
    let tail=xs[1:]
    print(xs)
    return tail
}
print(keep(1))
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"[1, 2, 3, 4]\n[2, 3, 4]\n")
        report=self.command("lower").stdout
        self.assertNotIn(b"escaping heap storage, statically unique scalar owner",report)
        self.assertNotIn(b"move dead scalar owner into independent range, no allocation",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_array_unique_packed>",listing)

    def test_explicit_copy_list_argument_moves_private_native_owner(self):
        source = """
noinline edit(copy list(int) xs,int n) {
    xs[0]=n
    xs.append(n+1)
    return xs
}
mut a=[1,2,3]
let b=edit(a,9)
print(a,b)
a[0]=99
print(a,b)
"""
        expected=b"[1, 2, 3] [9, 2, 3, 10]\n[99, 2, 3] [9, 2, 3, 10]\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            previous=None
            for program,selected in ((source,True),(source.replace("copy list(int)","list(int)"),False),(source,True)):
                self.source(program)
                self.assertEqual(self.command("run",*flags).stdout,expected)
                lower=self.command("lower",*flags).stdout
                self.assertEqual(b"private native list argument transfer" in lower,selected)
                listing=self.command("build","--asm","-j4",*flags).stdout
                image=(self.work/"main").read_bytes()
                self.command("build","--no-cache","-j1",*flags)
                self.assertEqual((self.work/"main").read_bytes(),image)
                if selected:
                    self.assertTrue(any(helper in listing for helper in (b"<rt_clone_unique_span>", b"<rt_clone_unique_packed>")))
                    self.assertIn(b"<rt_move_unique_packed>",listing)
                    for helper in (b"<rt_copy_packed>",b"<rt_set_packed>",b"<rt_push_packed>",b"<rt_enter>"):
                        self.assertNotIn(helper,listing)
                    if previous is not None:
                        self.assertEqual(image,previous)
                    previous=image

    def test_native_copy_parameter_preserves_owner_on_entry_and_body_failures(self):
        self.source("""
noinline stack_fail(copy list(int) xs) stack(1) {
    xs[0]=99
    return xs[0]
}
noinline heap_fail(copy list(int) xs) heap(0) {
    for i in 0..100 { xs.append(i) }
    return xs.len()
}
noinline run_stack(int n) {
    a=[n,n+1]
    return stack_fail(a)
}
noinline run_heap(int n) {
    a=[n,n+1]
    return heap_fail(a)
}
noinline repeat() heap(128) {
    for i in 1..1000 {
        match run_stack(i) { ok(_)=>assert false panic(e)=>assert e=="StackOverflow" }
        match run_heap(i) { ok(_)=>assert false err(e)=>assert e=="OutOfMemory" }
    }
    print("done")
}
repeat()
""")
        self.assertEqual(self.command("run").stdout,b"done\n")
        lower=self.command("lower").stdout
        for name in (b"stack_fail",b"heap_fail"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI, private native list argument transfer",lower)
        self.source("""
noinline edit(copy list(int) xs) {
    print("entered")
    xs[0]=99
    return xs[0]
}
noinline run() heap(16) {
    a=[1,2]
    return edit(a)
}
match run() { ok(v)=>print(v) err(e)=>print(e) }
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\n")
        self.assertIn(b"private native list argument transfer",self.command("lower").stdout)

    def test_native_copy_parameter_discard_and_closed_callers(self):
        discarded = """
noinline edit(copy list(int) xs) {
    xs[0]=99
    return xs
}
noinline run() heap(48) {
    a=[1,2]
    for i in 1..1000 { edit(a) }
    print(a)
}
run()
"""
        self.source(discarded)
        self.assertEqual(self.command("run").stdout,b"[1, 2]\n")
        self.assertIn(b"private native list argument transfer",self.command("lower").stdout)
        self.source("""
noinline edit(copy list(int) xs) { xs[0]=99; return xs }
noinline forward(list(int) xs) { return edit(xs) }
a=[1,2]
print(edit(a),forward(a),a)
""")
        self.assertEqual(self.command("run").stdout,b"[99, 2] [99, 2] [1, 2]\n")
        lower = self.command("lower").stdout
        self.assertIn(b"private native list argument transfer",lower)
        self.assertIn(b"noinline forward, typed argument frame ABI, packed list arguments, packed list result, statically unique result owner",lower)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_span:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.source(discarded)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_packed:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.assertNotIn(b"\nrt_retain_reference:", listing)

    def test_native_copy_parameter_relays_preserve_caller_owner_and_failure(self):
        self.source("""noinline edit(copy list(int) xs) { xs[0]=99; return xs }
noinline forward(list(int) xs) { return edit(xs) }
noinline outer(list(int) xs) { return forward(xs) }
noinline top(list(int) xs) { return outer(xs) }
a=[1,2]
print(edit(a),top(a),a)
""")
        expected = b"[99, 2] [99, 2] [1, 2]\n"
        self.assertEqual(self.command("run", "--no-cache").stdout, expected)
        self.assertEqual(self.command("run").stdout, expected)
        lower = self.command("lower").stdout
        for name in (b"forward", b"outer", b"top"):
            self.assertIn(b"noinline " + name + b", typed argument frame ABI, packed list arguments, packed list result, statically unique result owner", lower)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.source("""noinline edit(copy list(int) xs) { xs[0]=99; return xs }
noinline forward(list(int) xs) heap(16) { return edit(xs) }
noinline forward_fail(list(int) xs) heap(0) { return edit(xs) }
noinline run(int i) {
    a=[i,i+1]
    match forward_fail(a) { ok(v)=>print(v) err(e)=>print(e) }
    match forward(a) { ok(v)=>print(v) err(e)=>print(e) }
    print(a)
}
for i in 1..3 { run(i) }
""")
        self.assertEqual(self.command("run", "--no-cache").stdout,
            b"OutOfMemory\n[99, 2]\n[1, 2]\nOutOfMemory\n[99, 3]\n[2, 3]\nOutOfMemory\n[99, 4]\n[3, 4]\n")
        self.assertIn(b"private native list argument transfer", self.command("lower").stdout)

    def test_explicit_copy_from_borrowed_list_span_is_native_and_independent(self):
        source="""
noinline read(list(int) xs,int n) {
    y=copy(xs)
    y[0]=n
    y.append(n+1)
    print(y)
    return y.sum()
}
a=[1,2,3]
print(read(a,9),a)
print(read(a[1:],4),a)
"""
        expected=b"[9, 2, 3, 10]\n24 [1, 2, 3]\n[4, 3, 5]\n12 [1, 2, 3]\n"
        for target in ("v1","v3"):
            self.source(source)
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            lower=self.command("lower",*flags).stdout
            self.assertIn(b"noinline read, typed argument frame ABI, packed list arguments",lower)
            self.assertIn(b"native indexed store, statically unique owner",lower)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_clone_unique_span>",listing)
            self.assertNotIn(b"<rt_view_words>",listing)
            self.assertNotIn(b"<rt_copy_packed>",listing)
            self.assertNotIn(b"<rt_set_packed>",listing)
            self.assertNotIn(b"<rt_push_packed>",listing)

    def test_borrowed_list_copy_failure_precedes_body_and_escape_stays_checked(self):
        self.source("""
noinline read(list(int) xs) heap(0) {
    y=copy(xs)
    print("copied")
    return y.len()
}
list(int) empty=[]
print(read(empty))
match read([1,2]) { ok(v)=>print(v) err(e)=>print(e) }
""")
        self.assertEqual(self.command("run").stdout,b"copied\n0\nOutOfMemory\n")
        self.assertIn(b"noinline read, typed argument frame ABI, packed list arguments",self.command("lower").stdout)
        self.source("""
noinline escape(list(int) xs) {
    y=copy(xs)
    y[0]=99
    return y
}
a=[1,2,3]
print(escape(a),a)
""")
        self.assertEqual(self.command("run").stdout,b"[99, 2, 3] [1, 2, 3]\n")
        self.assertNotIn(b"noinline escape, typed argument frame ABI, packed list arguments",self.command("lower").stdout)

    def test_native_borrowed_clone_preserves_boolean_width_and_branch_mutation(self):
        self.source("""
noinline changed(list(bool) xs,bool replace) {
    y=copy(xs)
    if y.len()>0 { y[0]=replace }
    y.append(replace)
    return y[0]
}
list(bool) a=[true,false]
list(bool) empty=[]
print(changed(a,false),changed(a[1:],true),changed(empty,true),a,empty)
""")
        self.assertEqual(self.command("run").stdout,b"false true true [true, false] []\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"noinline changed, typed argument frame ABI, packed list arguments"),3)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_clone_unique_span>",listing)
        self.assertNotIn(b"<rt_copy_packed>",listing)

    def test_slice_clone_into_non_native_mutating_parameter_stays_compilable(self):
        self.source("""
scan(copy list(int) xs, int needle) {
    print(xs.index(needle) ?? -1, xs.count(needle), needle in xs, needle not in xs)
    xs.append(0)
}
run(int n) {
    values = [1, 99, 2, 99, 2, 99, 3]
    scan(values[1:], 2)
    scan(values[1:], 4)
    print(values)
}
run(2)
""")
        expected=b"1 2 true false\n-1 0 false true\n[1, 99, 2, 99, 2, 99, 3]\n"
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,expected)

    def test_last_use_scalar_list_arguments_transfer_unique_native_owners(self):
        self.source("""
noinline edit(list(int) xs,int n) {
    xs[0]=n
    xs.append(n+1)
    return xs
}
noinline work(int n) {
    a=[i for i in 1..n]
    return edit(a,n+2).sum()
}
a=[1,2,3]
b=edit(a,9)
print(b,edit([3,4],7),work(5))
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"[9, 2, 3, 10] [7, 4, 8] 29\n")
            self.assertEqual(self.command("lower",*flags).stdout.count(b"private native list argument transfer"),3)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_copy_packed>",b"<rt_set_packed>",b"<rt_push_packed>",b"<rt_enter>"):
                self.assertNotIn(helper,listing)

    def test_last_use_list_argument_cache_keeps_live_source_independent(self):
        source="""
noinline edit(list(int) xs,int n) { xs[0]=n; xs.append(n+1); return xs }
a=[1,2,3]
print(edit(a,9))
print(edit([4,5],7))
"""
        for live in (False,True,False):
            self.source(source+("print(a)\n" if live else ""))
            expected=b"[9, 2, 3, 10]\n[7, 5, 8]\n"+(b"[1, 2, 3]\n" if live else b"")
            self.assertEqual(self.command("run").stdout,expected)
            report=self.command("lower").stdout
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            self.assertEqual(report.count(b"private native list argument transfer"),0 if live else 2)

    def test_mutating_scalar_slice_argument_gets_native_independent_owner(self):
        self.source("""
scan(list(int) xs, int needle) {
    print(xs.index(needle) ?? -1, xs.count(needle), needle in xs, needle not in xs)
    xs.append(0)
}
run(int n) {
    values = [1, 99, 2, 99, 2, 99, 3]
    scan(values[1:], 2)
    scan(values[1:], 4)
}
run(2)
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"1 2 true false\n-1 0 false true\n")
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"private native list argument transfer"),2)
            self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
            self.assertIn(b"move dead scalar owner into independent range, no allocation",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_snapshot_unique_span>",b"<rt_take_unique_range>"):
                self.assertIn(helper,listing)
            for helper in (b"<rt_view_words>",b"<rt_copy_packed>",b"<rt_set_packed>",b"<rt_push_packed>",b"<rt_enter>"):
                self.assertNotIn(helper,listing)

    def test_mutating_slice_argument_mode_rolls_back_for_live_named_source(self):
        source="""
noinline edit(list(int) xs,int replacement) {
    xs[0]=replacement
    xs.append(replacement+1)
    return xs
}
a=[1,2,3,4,5]
b=edit(a[1:4],99)
print(a,b)
c=edit(a[2:],7)
print(c)
"""
        fallback=source.replace("c=edit(a[2:],7)","c=edit(a,7)").replace("print(c)","print(a,c)")
        for text in (source,fallback,source):
            self.source(text)
            native=text==source
            expected=b"[1, 2, 3, 4, 5] [99, 3, 4, 100]\n"+(b"[7, 4, 5, 8]\n" if native else b"[1, 2, 3, 4, 5] [7, 2, 3, 4, 5, 8]\n")
            self.assertEqual(self.command("run").stdout,expected)
            report=self.command("lower").stdout
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            self.assertEqual(report.count(b"private native list argument transfer"),2 if native else 0)

    def test_inferred_mutating_slice_copy_fails_before_entering_callee(self):
        self.source("""
noinline edit(list(int) xs) {
    print("entered")
    xs[0]=99
    return xs
}
noinline sample() heap(32) {
    a=[1,2,3,4,5]
    b=edit(a[1:3])
    return a[1]+b[0]
}
match sample() { ok(v)=>print(v) err(e)=>print(e) }
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\n")
        self.assertIn(b"private native list argument transfer",self.command("lower").stdout)

    def test_proved_absolute_borrowed_subview_clamps_dynamic_nonnegative_bounds(self):
        self.source("""
noinline show(list(int) xs,int lo,int hi) {
    if lo<0 { return }
    if hi<0 { return }
    print(xs[lo:hi])
}
a=[11,22,33,44]
list(int) empty=[]
show(a,1,3)
show(a,0,2147483647)
show(a,2147483647,2147483647)
show(a,3,1)
show(empty,0,3)
show(a,-1,2)
print(a)
""")
        self.assertEqual(self.command("run").stdout,b"[22, 33]\n[11, 22, 33, 44]\n[]\n[]\n[]\n[11, 22, 33, 44]\n")
        self.assertIn(b"inline absolute bounds",self.command("lower").stdout)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_view_borrowed_contiguous32>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)

    def test_reprove_scalar_owner_slices_after_native_copy_parameter_selection(self):
        source="""
noinline opaque(list(int) values) { values.append(99); print(values.len()) }
noinline scan(list(int) values) { print(values, values.sum()) }
run(int n,int step) {
    values=[i for i in 1..n]
    opaque(copy(values))
    scan(values[step:])
    scan(values[-2:])
}
run(5,2)
"""
        for text in (source, source+"""
noinline relay(list(int) values) { opaque(copy(values)); print(values) }
relay([7,8])
""", source):
            self.source(text)
            with_relay=text!=source
            expected=b"6\n[3, 4, 5] 12\n[4, 5] 9\n"+(b"3\n[7, 8]\n" if with_relay else b"")
            self.assertEqual(self.command("run").stdout,expected)
            report=self.command("lower").stdout
            self.assertEqual(report.count(b"private native list argument transfer"),2 if with_relay else 1)
            self.assertEqual(report.count(b"16-byte statically selected borrowed scalar snapshot"),2)
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            listing=self.command("build","--asm","--no-cache").stdout
            self.assertIn(b"<rt_clone_unique_packed>",listing)
            if with_relay:
                self.assertIn(b"<rt_clone_unique_span>",listing)
            self.assertNotIn(b"<rt_view_words>",listing)
            self.assertNotIn(b"<rt_clone>",listing)
            self.assertNotIn(b"<rt_copy_packed>",listing)
