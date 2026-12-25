import struct

from test_native_cross import CrossCase, TARGETS


class CrossOutcomes(CrossCase):
    def uncaught(self, text, output, diagnostics):
        self.source(text)
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target, "--asm")
                self.expect(target, output.encode(), status=1, diagnostics=diagnostics.encode())

    def test_scalar_widths_share_registers(self):
        self.output("""struct Mixed {
    signed char a
    unsigned char b
    short c
    unsigned short d
    int e
    unsigned int f
    bool g
    float h
    double i
}
struct Reals {
    float x
    float y
}
struct Longs {
    long a
    unsigned long b
    long c
    long d
    long e
}
struct Flag { bool on }
struct Small { short s }

int err(Mixed | Reals | Longs | Flag | Small) make(int k, double r) {
    if k == 0 { return err(Mixed(-5, 250, -30000, 65000, -2000000000, 4000000000, true, 1.5, -2.25)) }
    if k == 1 { return err(Reals(-0.5, 3.25)) }
    if k == 2 { return err(Longs(-1, 18446744073709551615, -9223372036854775807, 77, 5)) }
    if k == 3 { return err(Flag(r > 1.0)) }
    if k == 4 { return err(Small(-7)) }
    if k == 5 { return err(Flag(r < 1.0)) }
    return k
}

for k in 0..6 {
    match make(k, 2.5) {
        ok(v) => print("ok", v)
        err(Mixed m) => print(m.a, m.b, m.c, m.d, m.e, m.f, m.g, m.h, m.i)
        err(Reals r) => print(r.x, r.y)
        err(Longs l) => print(l.a, l.b, l.c, l.d, l.e)
        err(Flag f) => print("flag", f.on)
        err(Small s) => print("small", s.s)
    }
}
""", '-5 250 -30000 65000 -2000000000 4000000000 true 1.5 -2.25\n-0.5 3.25\n-1 18446744073709551615 -9223372036854775807 77 5\nflag true\nsmall -7\nflag false\nok 6\n')

    def test_large_payload_through_recursion(self):
        self.output("""struct Point {
    int x
    int y
}
struct Big {
    long a
    Point p
    double b
    short c
    long d
    Point q
    float f
    long e
    bool last
}
struct Tiny { int n }
int err(Big | Tiny) panic deep(int k, int n) {
    if n > 0 { return deep(k, n - 1) }
    if k == 0 { return err(Big(-1, Point(2, -3), 4.5, -6, 7000000000, Point(-8, 9), 0.25, 11, true)) }
    if k == 1 { return err(Tiny(n - 5)) }
    return k
}
for k in 0..2 {
    match deep(k, 5) {
        ok(v) => print("ok", v)
        err(Big b) => print(b.a, b.p.x, b.p.y, b.b, b.c, b.d, b.q.x, b.q.y, b.f, b.e, b.last)
        err(Tiny t) => print("tiny", t.n)
    }
}
""", '-1 2 -3 4.5 -6 7000000000 -8 9 0.25 11 true\ntiny -5\nok 2\n')

    def test_typed_text_and_built_in_failures(self):
        self.output("""struct Bad { int code }
struct Worse { long id }
int err panic f(int k, int d) {
    if k == 0 { return err(Bad(3)) }
    if k == 1 { return err("plain text") }
    if k == 2 { panic(Worse(-4)) }
    if k == 3 { panic("text panic") }
    if k == 4 { return floordiv(10, d) }
    return 2147483647 + k
}
for k in 0..5 {
    match f(k, k - 4) {
        ok(v) => print("ok", v)
        err(Bad b) => print("bad", b.code)
        err(e) => print("err", e)
        panic(Worse w) => print("worse", w.id)
        panic(DivisionByZero z) => print("division")
        panic(p) => print("panic", p)
    }
}
""", 'bad 3\nerr plain text\nworse -4\npanic text panic\ndivision\npanic IntegerOverflow\n')

    def test_partial_handlers_propagate_the_rest(self):
        self.output("""struct A { int a }
struct B { int b }
struct C { int c }
int err(A | B | C) low(int k) {
    if k == 0 { return err(A(1)) }
    if k == 1 { return err(B(2)) }
    if k == 2 { return err(C(3)) }
    return 100
}
int err(C | B) panic mid(int k) {
    return match low(k) {
        ok(v) => v + 1
        err(A a) => a.a + 10
    }
}
int err(B) panic top(int k) {
    return match mid(k) {
        ok(v) => v + 1
        err(C c) => c.c + 20
    }
}
int total = 0
for k in 0..3 {
    int part = match top(k) { ok(v) => v err(B b) => b.b + 1000 }
    print(part)
    total += part
}
print(total)
""", '12\n1002\n23\n102\n1139\n')

    def test_leaf_functions(self):
        self.output("""struct Range {
    int low
    int high
    int got
}
int err(Range) check(int low, int high, int got) {
    if got < low || got > high { return err(Range(high, low, got)) }
    return got
}
double err(Range) area(double x, float y, int n) {
    if n > 3 { return err(Range(n, -n, 7)) }
    return x * y
}
for i in 0..3 {
    match check(1, 2, i) { ok(v) => print("in", v) err(Range r) => print("out", r.low, r.high, r.got) }
}
match area(1.5, 2.0, 4) { ok(v) => print(v) err(Range r) => print(r.low, r.high, r.got) }
match area(1.5, 2.0, 3) { ok(v) => print(v) err(Range r) => print(r.low, r.high, r.got) }
""", 'out 2 1 0\nin 1\nin 2\nout 2 1 3\n4 -4 7\n3.0\n')

    def test_fieldless_failures(self):
        self.output("""struct Eof {}
struct Halt {}
int err(Eof | Halt) f(int n) {
    if n == 1 { return err(Eof()) }
    if n == 2 { return err(Halt()) }
    return n
}
for i in 0..3 {
    match f(i) { ok(v) => print(v) err(Eof e) => print("eof") err(Halt e) => print("halt") }
}
""", '0\neof\nhalt\n3\n')

    def test_a_caught_failure_leaves_an_unused_scheduler(self):
        self.output("""struct Broken { int at; int why }
noinline int err(Broken) check(int i) {
    if i == 2 { return err(Broken(i, i * 10)) }
    return i
}
class Stop {
    handle {
        Check(v), k => {
            if (v > 7) { return }
            k(v * 2)
        }
    }
}
noinline double_it(int n) { return n * 2 }
step(int i) {
    apply (sched = Scheduler()) {
        let twice = double_it(i)
        let d = perform Check(i)
        print("step", i, d, check(i), twice)
    }
}
noinline run(int first, int last) {
    apply (stop = Stop()) {
        for i in first..last {
            match step(i) {
                ok(_) => print("fine", i)
                err(Broken b) => print("broken", b.at, b.why)
                panic(p) => print("panic", p)
            }
        }
        print("finished")
    }
    print("left")
}
run(3, 4)
run(1, 3)
run(2, 2)
run(6, 9)
print("end")
""", "step 3 6 3 6\nfine 3\nstep 4 8 4 8\nfine 4\nfinished\nleft\nstep 1 2 1 2\nfine 1\nbroken 2 20\nstep 3 6 3 6\nfine 3\nfinished\nleft\nbroken 2 20\nfinished\nleft\nstep 6 12 6 12\nfine 6\nstep 7 14 7 14\nfine 7\nleft\nend\n")

    def test_uncaught_integers(self):
        self.uncaught("""struct Bad {
    int code
    long when
}
int err(Bad) f(int n) {
    if n > 2 { return err(Bad(-n, 123456789012)) }
    return n
}
print(f(1))
print(f(3))
""", '1\n',
                      'err at line 6: Bad {code=-3, when=123456789012}\n')

    def test_uncaught_reals_and_flags(self):
        self.uncaught("""struct Worse {
    bool a
    float b
    double c
    unsigned long d
}
int panic(Worse) f(int n) {
    if n > 2 { panic(Worse(true, 0.1, -1.0e300, 18446744073709551615)) }
    return n
}
print(f(1), 2.5)
print(f(3))
""", '1 2.5\n',
                      'panic at line 8: Worse {a=true, b=0.1, c=-1e+300, d=18446744073709551615}\n')

    def test_uncaught_no_fields(self):
        self.uncaught("""struct Eof {}
int err(Eof) f(int n) {
    if n > 2 { return err(Eof()) }
    return n
}
print(f(3))
""", '',
                      'err at line 3: Eof\n')

    def test_uncaught_text_failure_beside_typed_ones(self):
        self.uncaught("""struct Bad { int code }
struct Worse { int code }
int err panic f(int k) {
    if k == 0 { return err(Bad(3)) }
    if k == 1 { return err("plain text") }
    if k == 2 { panic(Worse(-4)) }
    return 2147483647 + k
}
int err panic g(int k) { return match f(k) { ok(v) => v err(Bad b) => b.code } }
print(g(0))
print(g(1))
""", '3\n',
                      'err at line 5: plain text\n')

    def test_uncaught_typed_panic(self):
        self.uncaught("""struct Bad { int code }
struct Worse { int code }
int err panic f(int k) {
    if k == 0 { return err(Bad(3)) }
    if k == 1 { return err("plain text") }
    if k == 2 { panic(Worse(-4)) }
    return 2147483647 + k
}
int err panic g(int k) { return match f(k) { ok(v) => v err(Bad b) => b.code } }
print(g(0))
print(g(2))
""", '3\n',
                      'panic at line 6: Worse {code=-4}\n')

    def test_failures_return_through_sibling_jumps(self):
        source = """struct Odd { int n }
struct Even { int n; int twice; str label }
struct Halt { long code; long a; long b; long c; long d; long e }
noinline int err(Odd | Even) panic(Halt | IntegerOverflow) odd(int n) {
    if n == 0 { return err(Odd(n)) }
    if n == 100 { return 7 }
    if n == 77 { panic(Halt((long) n * 1000, 1, 2, 3, 4, 5)) }
    become even(n - 1, n, n + 1, n + 2)
}
noinline int err(Odd | Even) panic(Halt | IntegerOverflow) even(int n, int a, int b, int c) {
    if n == 0 { return err(Even(a, b + c, "even")) }
    become odd(n - 1)
}
"""
        self.output(source + """show(int n) {
    match odd(n) {
        ok(v) => print("ok", v)
        err(Odd e) => print("odd", e.n)
        err(Even e) => print("even", e.n, e.twice, e.label)
        panic(Halt h) => print("halt", h.code, h.a + h.b + h.c + h.d + h.e)
    }
}
show(40)
show(41)
show(98)
show(5000)
show(79)
show(100)
""", 'odd 0\neven 1 5 even\nodd 0\nok 7\nhalt 77000 15\nok 7\n')
        self.uncaught(source + "print(odd(43))\n", '', "err at line 11: Even {n=1, twice=5, label=even}\n")

    def test_failure_images_are_reproducible(self):
        self.source("""struct Point {
    int x
    int y
}
struct Big {
    long a
    Point p
    double b
    short c
    long d
    Point q
    float f
    long e
    bool last
}
struct Tiny { int n }
int err(Big | Tiny) panic deep(int k, int n) {
    if n > 0 { return deep(k, n - 1) }
    if k == 0 { return err(Big(-1, Point(2, -3), 4.5, -6, 7000000000, Point(-8, 9), 0.25, 11, true)) }
    if k == 1 { return err(Tiny(n - 5)) }
    return k
}
for k in 0..2 {
    match deep(k, 5) {
        ok(v) => print("ok", v)
        err(Big b) => print(b.a, b.p.x, b.p.y, b.b, b.c, b.d, b.q.x, b.q.y, b.f, b.e, b.last)
        err(Tiny t) => print("tiny", t.n)
    }
}
""")
        for target in TARGETS:
            with self.subTest(target=target):
                image = self.build(target, "-j1", "--no-cache")[0]
                self.assertEqual(struct.unpack_from("<H", image, 56)[0], 2)
                self.assertEqual(image, self.build(target, "-j4")[0])
                self.assertEqual(image, self.build(target)[0])

    def test_uncaught_wide_nested_payload_uses_caller_storage(self):
        self.uncaught("""struct Point { int x; int y }
struct Big {
    long a
    Point p
    double b
    long d
    Point q
    float f
    long e
    bool last
}
noinline int err(Big) panic deep(int n) {
    if n > 0 { return deep(n-1) }
    return err(Big(-1, Point(2, -3), 4.5, 7000000000, Point(-8, 9), 0.25, 11, false))
}
print(deep(5))
""", "", "err at line 14: Big {a=-1, p.x=2, p.y=-3, b=4.5, d=7000000000, q.x=-8, q.y=9, f=0.25, e=11, last=false}\n")

    def test_wide_caught_outcome_survives_a_second_nested_call(self):
        self.output("""struct Big { long a; long b; long c; long d; long e; long f; long g }
noinline int err(Big) panic bad(int n) {
    return err(Big(n,n+1,n+2,n+3,n+4,n+5,n+6))
}
noinline verify(int n) {
    match bad(n) {
        ok(_) => print("ok")
        err(Big first) => {
            match bad(n+100) {
                ok(_) => print("ok")
                err(Big second) => print(first.a, first.g, second.a, second.g)
            }
        }
    }
}
verify(10)
verify(20)
""", "10 16 110 116\n20 26 120 126\n")

    def test_wide_payload_guard_refusal_keeps_caller_storage_valid(self):
        self.output("""struct Big { long a; long b; long c; long d; long e; long f; long g }
noinline int err(Big | TooDeep) panic depth(int n, int d) recursion(3) {
    if d>0 { return depth(n,d-1) }
    if n<0 { return err(Big(n,n+1,n+2,n+3,n+4,n+5,n+6)) }
    return n
}
noinline report(int d) {
    match depth(-10,d) {
        ok(v)=>print(v)
        err(Big b)=>print(b.a,b.g)
        err(e)=>print(e)
    }
}
report(2)
report(3)
report(0)
match depth(8,2) {ok(v)=>print(v) err(_)=>print("bad")}
""", "-10 -4\nTooDeep\n-10 -4\n8\n")

    def test_wide_success_packet_and_failure_packet_are_disjoint(self):
        self.output("""struct Big { long a; long b; long c; long d; long e; long f; long g }
noinline Big err(Big) panic step(Big n,int i) {
    if i<0 { return err(Big(n.g,n.f,n.e,n.d,n.c,n.b,n.a)) }
    return Big(n.a+i,n.b,n.c,n.d,n.e,n.f,n.g)
}
noinline int64 err(Big) panic twice(int n) {
    let base=Big(1,2,3,4,5,6,7)
    let a=step(base,n)
    let b=step(a,n-1)
    return b.a*100+b.g
}
noinline report(int n) {
    match twice(n) {ok(v)=>print(v) err(Big b)=>print(b.a,b.g)}
}
report(2)
report(0)
report(-1)
""", "407\n7 1\n7 1\n")

    def test_wide_local_catch_rethrows_exact_fields(self):
        self.output("""struct Big { long a; long b; long c; long d; long e; long f; long g }
noinline int err(Big) panic low(int n) { return err(Big(n,n+1,n+2,n+3,n+4,n+5,n+6)) }
noinline int err(Big | WriteFailed) panic mid(int n) {
    match low(n) {
        ok(v)=>return v
        err(Big first)=>{
            match low(n+100) {
                ok(v)=>return v
                err(Big second)=>{
                    if n<0 {return err(first)}
                    print(second.a,second.g)
                    return (int)(first.a+first.g)
                }
            }
        }
    }
}
noinline report(int n) {
    match mid(n) {ok(v)=>print(v) err(Big b)=>print(b.a,b.g)}
}
report(5)
report(-5)
""", "105 111\n16\n-5 1\n")

    def test_text_fields(self):
        self.output("""struct Named {
    int code
    str name
}
struct Pair {
    str left
    str right
}
int err(Named | Pair) find(int k, str who) {
    if k == 0 { return err(Named(12, "missing")) }
    if k == 1 { return err(Pair("a", "")) }
    if k == 2 { return err(Named(-1, who)) }
    if k == 3 { return err(Pair(who, "tail")) }
    return k
}
int err(Named | Pair) panic outer(int k) { return find(k, "héllo") + 1 }
for k in 0..4 {
    match outer(k) {
        ok(v) => print("ok", v)
        err(Named n) => print(n.code, n.name, n.name.len())
        err(Pair p) => print(p.left, "|", p.right, "|")
    }
}
""", '12 missing 7\na |  |\n-1 héllo 6\nhéllo | tail |\nok 5\n')

    def test_failures_beside_records_passed_by_value(self):
        self.output("""struct Pair {
    int a
    float b
}
struct Named {
    str name
    int at
}
struct Bad {
    int code
    float when
}
noinline Pair err(Bad) panic(IntegerOverflow) step(Pair p, int by) {
    if by == 3 { return err(Bad(p.a, p.b)) }
    return Pair(p.a + by, p.b * 2.0)
}
noinline Named err(Bad | Named) panic(IntegerOverflow) label(Named n, Pair p, int by) {
    if by == 5 { return err(Named(n.name, by)) }
    let q = step(p, by)
    return Named(n.name, n.at + q.a)
}
report(int by) {
    match label(Named("widget", 10), Pair(by, 1.5), by) {
        ok(n) => print("ok", n.name, n.at)
        err(Bad b) => print("bad", b.code, b.when)
        err(Named n) => print("named", n.name, n.at)
    }
}
report(1)
report(3)
report(5)
report(7)
""", "ok widget 12\nbad 3 1.5\nnamed widget 5\nok widget 24\n")
        self.output("""struct Wide {
    int a
    int b
    int c
    int d
    int e
    str f
}
noinline Wide err(Wide) panic(IntegerOverflow) grow(Wide w, int by) {
    if by == 2 { return err(Wide(w.e, w.d, w.c, w.b, w.a, w.f)) }
    return Wide(w.a + by, w.b, w.c, w.d, w.e, w.f)
}
noinline int err(Wide) panic(IntegerOverflow) twice(Wide w, int by) {
    let x = grow(w, by)
    let y = grow(x, by + 1)
    return y.a * 100 + y.e
}
report(int by) {
    match twice(Wide(1, 2, 3, 4, 5, "wide"), by) {
        ok(n) => print("ok", n)
        err(Wide w) => print("err", w.a, w.b, w.c, w.d, w.e, w.f)
    }
}
report(0)
report(1)
report(2)
""", "ok 205\nerr 5 4 3 2 2 wide\nerr 5 4 3 2 1 wide\n")
        self.uncaught("""struct Bad {
    int code
    str why
}
struct Pair {
    int a
    int b
}
noinline Pair err(Bad) panic(IntegerOverflow) step(Pair p, int by) {
    if by == 3 { return err(Bad(p.a + p.b, "three")) }
    return Pair(p.a + by, p.b)
}
let one = step(Pair(1, 2), 1)
print(one.a, one.b)
let two = step(one, 3)
print(two.a, two.b)
""", "2 2\n", "err at line 10: Bad {code=4, why=three}\n")

    def test_uncaught_text(self):
        self.uncaught("""struct Name {
    str text
    int n
}
int err(Name) f(int n) {
    if n > 2 { return err(Name("two words", n)) }
    return n
}
print(f(3))
""", '',
                      'err at line 6: Name {text=two words, n=3}\n')

    def test_uncaught_large_nested_payload(self):
        self.uncaught("""struct Point {
    int x
    int y
}
struct Big {
    long a
    Point p
    double b
    long d
    Point q
    float f
    long e
    bool last
    str why
}
int err(Big) f(int n) {
    if n > 2 { return err(Big(-1, Point(2, -3), 4.5, 7000000000, Point(-8, 9), 0.25, 11, false, "because")) }
    return n
}
print(f(3))
""", '',
                      'err at line 17: Big {a=-1, p.x=2, p.y=-3, b=4.5, d=7000000000, q.x=-8, q.y=9, f=0.25, e=11, last=false, why=because}\n')


    def test_static_utf16_outcomes_in_calls_and_root_diagnostics(self):
        source = """struct Wide { utf16 message; int code }
noinline int err(Wide) fail(utf16 message,int code) {
    if code<0 {return err(Wide(message,code))}
    return code
}
noinline int err(Wide) forward(int n) {
    return fail(utf16("é𐐨"),n)
}
match forward(-3) {ok(v)=>print(v) err(Wide b)=>print(b.message,b.code)}
"""
        self.output(source, "é𐐨 -3\n")
        self.uncaught(source + "print(forward(-4))\n", "é𐐨 -3\n",
                      "err at line 3: Wide {message=é𐐨, code=-4}\n")

    def test_static_text_outcome_refuses_unproved_subview_header(self):
        self.source("""struct Bad {str message}
noinline int err(Bad | OutOfMemory) panic fail(str message) {
    return err(Bad(copy(message[1:])))
}
match fail("abc") {ok(v)=>print(v) err(Bad b)=>print(b.message)}
""")
        for target in TARGETS:
            with self.subTest(target=target):
                result = self.command("build","--target="+target,status=1)
                self.assertIn(b"typed string outcome without a proven static whole header",result.stderr)

    def test_static_text_outcome_header_is_emitted_only_for_required_origins(self):
        self.source("""struct Bad {str message}
noinline int err(Bad) make(str message,int n) {
    if n<0 {return err(Bad(message))}
    return n
}
print("ordinary-literal-without-header")
match make("required-header", -3) {ok(v)=>print(v) err(Bad b)=>print(b.message)}
""")
        for target in TARGETS:
            with self.subTest(target=target):
                image = self.build(target,"--no-cache")[0]
                header = b"required-header"
                ordinary = b"ordinary-literal-without-header"
                pos = image.index(header)
                self.assertEqual(struct.unpack_from("<Q", image, pos-8)[0],len(header))
                self.assertNotEqual(struct.unpack_from("<Q", image,image.index(ordinary)-8)[0],len(ordinary))
                self.expect(target,b"ordinary-literal-without-header\nrequired-header\n")

    def test_static_header_proof_checks_all_call_origins(self):
        self.source("""struct Bad {str message}
noinline int err(Bad) fail(str message) {return err(Bad(message))}
match fail("abc") {ok(v)=>print(v) err(Bad b)=>print(b.message)}
let other=copy("def"[1:])
match fail(other) {ok(v)=>print(v) err(Bad b)=>print(b.message)}
""")
        for target in TARGETS:
            with self.subTest(target=target):
                result = self.command("build","--target="+target,status=1)
                self.assertIn(b"typed string outcome without a proven static whole header",result.stderr)

    def test_self_tail_loop_passes_scalar_payloads(self):
        self.output("""struct Bad { int code; long n }
noinline int err(Bad) panic step(int n, int code) {
    if n<=0 {
        if code==1 { return err(Bad(code,111)) }
        return code
    }
    become step(n-1, code)
}
for i in 0..2 {
    match step(100000,i) {
        ok(v)=>print("ok",v)
        err(Bad b)=>print(b.code,b.n)
        err(e)=>print(e)
        panic(p)=>print(p)
    }
}
""", "ok 0\n1 111\nok 2\n")

    def test_sibling_tail_forwards_wide_payload_and_spilled_arguments(self):
        self.output("""struct Small { int code }
struct Large { long a; long b; long c; long d; long e; long f; str text }
noinline int err(Small | Large) panic odd(int n,int code,long a,long b,long c,long d,long e,long f,long g,long h) {
    if n<=0 {
        if code==1 { return err(Small(code)) }
        if code==2 { return err(Large(a,b,c,d,e,f,"odd")) }
        return code+10
    }
    become even(n-1,code)
}
noinline int err(Small | Large) panic even(int n,int code) {
    if n<=0 {
        if code==1 { return err(Small(code+10)) }
        if code==2 { return err(Large(11,22,33,44,55,66,"even")) }
        return code+20
    }
    become odd(n-1,code,1,2,3,4,5,6,7,8)
}
for code in 0..3 {
    match even(100000,code) { ok(v)=>print("even",v) err(Small s)=>print("small",s.code) err(Large l)=>print(l.a,l.b,l.c,l.d,l.e,l.f,l.text) err(e)=>print(e) panic(p)=>print(p) }
    match odd(100000,code,1,2,3,4,5,6,7,8) { ok(v)=>print("odd",v) err(Small s)=>print("small",s.code) err(Large l)=>print(l.a,l.b,l.c,l.d,l.e,l.f,l.text) err(e)=>print(e) panic(p)=>print(p) }
}
""", "even 20\nodd 10\nsmall 11\nsmall 1\n11 22 33 44 55 66 even\n1 2 3 4 5 6 odd\neven 23\nodd 13\n")

    def test_uncaught_failure_of_unbounded_recursion(self):
        source = """struct Deep { int n; str text }
noinline int err panic down(int n) {
    if n == 0 { return err(Deep(n, "bottom")) }
    if n == -7 { return n }
    return down(n - 1) + 1
}
print(down(-3))
print(down(%d))
"""
        self.uncaught(source % 200, "-3\n", "err at line 3: Deep {n=0, text=bottom}\n")
        self.uncaught(source % 100000000, "-3\n", "panic at line 2: StackOverflow\n")

    def test_inline_private_wide_error_row_stays_local(self):
        self.output("""struct Hidden { long a; long b; long c; long d; long e; long f; str text }
struct Bad { int code }
inline int err(Hidden) check(int n) {
    if n==1 { return err(Hidden(1,2,3,4,5,6,"hidden")) }
    return n
}
inline int err(Bad) panic combine(int n) {
    v = match check(n) { ok(v)=>v err(Hidden h)=> (int)h.a + h.text.len() }
    if n==2 { return err(Bad(n)) }
    return v
}
for n in 0..3 {
    match combine(n) { ok(v)=>print("ok",v) err(Bad b)=>print(b.code) panic(p)=>print(p) }
}
""", "ok 0\nok 7\n2\nok 3\n")

    def test_native_parent_outcome_patterns(self):
        self.output("""class Fault { int code }
class Timeout extends Fault { int delay }
class Refused extends Fault { double load }
noinline int err(Fault | Timeout | Refused) serve(int n) {
    if n == 1 { return err(Fault(4)) }
    if n == 2 { return err(Timeout(5,60)) }
    if n == 3 { return err(Refused(6,0.5)) }
    return n
}
for n in 0..4 {
    print(match serve(n) {ok(v)=>v err(Timeout e)=>e.delay err(Fault e)=>e.code*10})
}
""", '0\n40\n60\n60\n4\n')

    def test_native_builtin_outcome_patterns(self):
        self.output("""noinline int err(IntegerOverflow | InvalidInteger) panic(OutOfMemory | OutOfBounds) pick(int n) {
    if n == 1 { err(IntegerOverflow()) }
    if n == 2 { err(InvalidInteger()) }
    if n == 3 { panic(OutOfMemory()) }
    if n == 4 { panic(OutOfBounds()) }
    return n
}
for n in 0..4 {
    match pick(n) { ok(v)=>print(v) err(IntegerOverflow _) => print("err overflow") panic(OutOfMemory _) => print("panic memory") err(e)=>print(e) panic(p)=>print(p)}
}
""", '0\nerr overflow\nInvalidInteger\npanic memory\nOutOfBounds\n')

    def test_untyped_arm_formats_each_type(self):
        self.output("""struct A { int a }
struct B {
    str b
    int c
}
int err f(int k) {
    if k == 0 { return err(A(1)) }
    if k == 1 { return err(B("bee", 2)) }
    if k == 2 { return err("text") }
    return 7
}
for k in 0..3 {
    match f(k) { ok(v) => print(v) err(e) => print("failed", e) }
}
for k in 0..3 {
    print(match f(k) { ok(v) => v _ => -1 })
}
""", 'failed A(a=1)\nfailed B(b=bee, c=2)\nfailed text\n7\n-1\n-1\n-1\n7\n')

    def test_failures_leave_a_handler_arm_that_may_not_resume(self):
        self.output("""struct Denied {
    int code
}
int err panic rule(int v) {
    if v == 2 { return err(Denied(v)) }
    if v == 3 { return err("three") }
    if v == 4 { return err(OutOfMemory()) }
    if v == 5 { panic("five") }
    return floordiv(100, v - 6)
}
class Stop {
    handle {
        Check(v), k => {
            if (v > 7) { return }
            k(rule(v))
        }
    }
}
noinline attempt(int first, int last) {
    apply (stop = Stop()) {
        for i in first..last {
            match perform Check(i) {
                ok(n) => print("step", i, n)
                err(e) => print("inside", i, e)
                panic(p) => print("panic", i, p)
            }
        }
        print("finished")
    }
    print("left")
}
attempt(1, 7)
attempt(6, 9)
""", "step 1 -20\ninside 2 Denied(code=2)\ninside 3 three\ninside 4 OutOfMemory\npanic 5 five\npanic 6 DivisionByZero\nstep 7 100\nfinished\nleft\npanic 6 DivisionByZero\nstep 7 100\nleft\n")
        self.uncaught("""struct Denied {
    int code
    int seen
}
int err(Denied) panic rule(int v) {
    if v == 2 { return err(Denied(v, v * 10)) }
    return v * 2
}
class Stop {
    handle {
        Check(v), k => {
            if (v > 3) { return }
            k(rule(v))
        }
    }
}
noinline int err(Denied | WriteFailed) panic attempt(int first, int last) {
    mut seen = 0
    apply (stop = Stop()) {
        for i in first..last {
            let doubled = perform Check(i)
            print("step", i, doubled)
            seen += doubled
        }
        print("finished")
    }
    return seen
}
report(int first, int last) {
    match attempt(first, last) {
        ok(n) => print("seen", n)
        err(Denied d) => print("denied", d.code, d.seen)
        err(WriteFailed) => print("write")
    }
}
report(3, 3)
report(3, 9)
report(1, 9)
print(attempt(1, 9))
""", "step 3 6\nfinished\nseen 6\nstep 3 6\nseen 6\nstep 1 2\ndenied 2 20\nstep 1 2\n",
                      "err at line 6: Denied {code=2, seen=20}\n")
