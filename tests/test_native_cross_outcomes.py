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
