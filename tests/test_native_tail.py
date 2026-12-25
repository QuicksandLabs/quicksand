import json
import re
import shutil
import subprocess

from support import CompilerCase
from test_native_abi import body, mixed


class TailCalls(CompilerCase):
    countdown = """int panic dec(int n, int x) {
    if n <= 0 { return x }
    become dec(n - 1, x + 1)
}
print(dec(1000000, 3))
"""
    parity = """bool odd(int n) {
    if n <= 0 { return false }
    become even(n - 1)
}
bool even(int n) {
    if n <= 0 { return true }
    become odd(n - 1)
}
"""
    varying = """int panic one(int n) {
    if n == 0 { return 0 }
    become two(n - 1, n, n + 3)
}
int panic two(int n, int a, int b) {
    if n == 0 { return a + b }
    become three(n - 1, b, a + 1, a, b - 1, a, b, a, b)
}
int panic three(int n, int a, int b, int c, int d, int e, int f, int g, int h) {
    if n == 0 { return a + b + c + d + e + f + g + h }
    become one(n - 1)
}
print(one(30000), one(30001), one(30002))
"""
    managed = """list(int) err panic down(list(int) xs, int n) {
    if n <= 0 { return xs }
    xs[0] += 1
    become up(n - 1, xs)
}
list(int) err panic up(int n, list(int) ys) {
    if n <= 0 { return ys }
    ys[0] += 2
    become down(ys, n - 1)
}
"""

    def listing(self, *args):
        return self.command("build", "--asm", *args).stdout.decode()

    def test_self_backedge_and_inferred_return(self):
        self.source(self.countdown)
        self.assertIn(b"tail loop dec", self.command("build", "--diff").stdout)
        self.assertIn(b"tail loop dec", self.command("lower").stdout)
        self.assertEqual(self.command("run").stdout, b"1000003\n")
        code = body(self.listing(), "dec")
        self.assertNotIn("<dec>", code)
        self.assertIn("jmp ", code)
        self.assertNotIn("rt_tail", self.listing())
        self.assertNotIn(b"unknown", self.command("stack").stdout)
        self.output("f(x) { if x > 0 { become f(x - 1) }; return x }\nprint(f(1000000))", "0\n")
        self.output(self.countdown.replace("int panic dec(int n, int x)", "dec(n, x)"), "1000003\n")

    def test_sibling_jumps_only_in_compatible_scalar_frames(self):
        program = self.parity + "print(odd(789123), even(456780))"
        self.output(program, "true true\n")
        first = self.listing()
        for caller, callee in [("odd", "even"), ("even", "odd")]:
            code = body(first, caller)
            self.assertRegex(code, rf"jmp 0x[0-9a-f]+ <{callee}>")
            self.assertNotIn("call ", code)
        self.assertNotIn("rt_tail", first)
        self.assertNotIn("rt_word_tail", first)
        self.output(program + "\nprint([1])", "true true\n[1]\n")
        native = self.listing()
        self.assertIn("rt_word_tail_leave", native)
        self.assertNotIn("rt_tail_leave", native)
        self.assertNotIn("rt_tail_enter", native)
        self.source(program)
        self.assertEqual(self.listing(), first)

    def test_changing_arity_and_large_stage_does_not_grow_stack(self):
        self.output(self.varying, "0 5 28\n")
        report = self.command("stack").stdout.decode()
        peaks = re.findall(r"(?:one|two|three): frame \d+ bytes, peak (\d+) bytes, limiting tail jump", report)
        self.assertEqual(len(peaks), 3, report)
        self.assertEqual(len(set(peaks)), 1)
        self.assertLess(int(peaks[0]), 4096)
        first = self.listing()
        for name in ("one", "two", "three"):
            code = body(first, name)
            self.assertIn("<rt_word_tail_begin>", code)
            self.assertIn("<rt_word_tail_leave>", code)
            self.assertNotIn("<rt_tail_begin>", code)
            self.assertNotIn("<rt_tail_enter>", code)
            self.assertNotIn("<rt_tail_leave>", code)
        self.assertEqual(self.listing(), first)
        self.assertEqual(self.listing("--no-cache"), first)
        self.assertIn(b"tail jump two", self.command("lower").stdout)

    def test_native_record_sibling_tails_in_ordinary_executable(self):
        self.output("""
struct Pair { int a; double b }
first(Pair p,int n) {
    if n <= 0 { return p }
    become second(n-1,p.a,p.b)
}
second(int n,int a,double b) {
    if n <= 0 { return Pair(a,b) }
    become first(Pair(a,b+0.5),n-1)
}
v = first(Pair(-123,1.0),100001)
print(v.a,v.b)
print([1,2])
""", "-123 25001.0\n[1, 2]\n")
        listing = self.listing()
        for name in ("first", "second"):
            code = body(listing, name)
            self.assertIn("<rt_word_tail_begin>", code)
            self.assertIn("<rt_word_tail_leave>", code)
            self.assertNotIn("<rt_tail_enter>", code)
        self.assertEqual(self.listing("--no-cache"), listing)

    def test_large_mixed_arguments_and_incoming_stack_reuse(self):
        for count in (1, 15, 31, 64):
            source, types, values, expected = mixed(count)
            args = ", ".join(map(str, values))
            names = ", ".join(f"x{j}" for j in range(count))
            params = ", ".join(f"{t} x{j}" for j, t in enumerate(types))
            decl = source.split("\n", 1)[0]
            with self.subTest(count=count):
                self.output(source.replace("return kernel(", "become kernel("), f"{expected}\n")
                self.output(f"{decl}\nrelay({params}) {{ become kernel({names}) }}\nprint(relay({args}))",
                            f"{expected}\n")
                self.assertRegex(body(self.listing(), "relay"), r"jmp 0x[0-9a-f]+ <kernel>")

    def test_permutations_integer_float_and_vector(self):
        self.output("""
int panic step(int n, int a, int b, int c, int d, int e, int f, int g, int h, int i) {
    if n <= 0 { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i }
    become next(n - 1, b, c, d, e, f, g, h, i, a)
}
int panic next(int n, int a, int b, int c, int d, int e, int f, int g, int h, int i) {
    become step(n, a, b, c, d, e, f, g, h, i)
}
print(step(100000, 1, 2, 3, 4, 5, 6, 7, 8, 9))
""", "249\n")
        self.output("""
double f(int n, double a, double b) {
    if n <= 0 { return a + b }
    become f(n - 1, b, a + 1.0)
}
print(f(50000, 2.0, 4.0))
""", "50006.0\n")
        self.output("""
f(float8 x, int n) { if n <= 0 { return x.sum() }; become f(x + 1, n - 1) }
print(f(float8(1, 2, 3, 4, 5, 6, 7, 8), 20000))
""", "160036.0\n")
        self.assertEqual(self.command("run", "--target=v1").stdout, b"160036.0\n")

    def test_preserves_argument_order_defaults_and_early_failure(self):
        decl = """show(int x) { print(x); return x }
assemble(int a, int b, int c=6) { return a*100 + b*10 + c }
"""
        self.output(decl + "launch(int n) { become assemble(b=show(n+1), a=show(n)) }\nprint(launch(2))",
                    "3\n2\n236\n")
        self.source(decl + "launch(int n) { become assemble(show(1), floordiv(show(2), n), show(3)) }\n"
                    "print(launch(0))")
        run = self.command("run", status=1)
        self.assertEqual(run.stdout, b"1\n2\n")
        self.assertIn(b"panic at line 3: DivisionByZero", run.stderr)

    def test_cow_ownership_transfer_and_static_storage(self):
        self.output(self.managed + """
list(int) err panic boot() heap(4096) { return down([1, 2], 50001) }
x = [1, 2, 3]
print(down(x, 10000), x)
print(boot())
""", "[15001, 2, 3] [1, 2, 3]\n[75002, 2]\n")
        self.output("""
struct Node { list(int) a; str b; int c }
step(Node p, int n) {
    if n <= 0 { return p }
    p.a[1] += 1
    p.c += 1
    become step(p, n - 1)
}
x = Node([2, 3], "hi", 10)
y = step(x, 1000)
print(x.a, x.b, x.c, y.a, y.b, y.c)
""", "[2, 3] hi 10 [2, 1003] hi 1010\n")
        self.output("""
take(list(int) a) { return a[0] + a[2] }
launch(int n) { int x[3] = [n, n, n]; become take(x) }
print(launch(11))
""", "22\n")

    def test_no_result_never_tuple_method_and_heap_temporary(self):
        self.output("""
pair(a, b) { return a, b }
swap(a, b) { become pair(b, a) }
show(x) { print(x) }
relay(x) { become show(x) }
zero() { become finish() }
finish() { print(3) }
fail() { panic("bad") }
abort() { become fail() }
length(str s) { return s.len() }
temp(int x) { become length(f"a{x}bc") }
dataclass X { int x; y(int n) { return x+n }; go(int n) { become this.y(n) } }
zero()
relay(swap(3, 4))
match abort() { panic(e) => print(e) }
a = X(4)
print(a.go(10), temp(123))
""", "3\n(4, 3)\nbad\n14 6\n")

    def test_mixed_tail_and_regular_recursion(self):
        self.output("""
int panic start(int n, int x) {
    if n <= 0 { return x }
    if n % 2 == 0 { become start(n - 1, x + n) }
    become recover(n - 1, x - n)
}
int panic recover(int n, int x) { become start(n, x) }
print(start(100000, 0))
""", "50000\n")
        self.assertNotIn(b"unknown", self.command("stack").stdout)
        self.output("""
int panic x(int n) { if n <= 0 { return n }; return y(n - 1) }
int panic y(int n) { become x(n) }
print(x(20))
""", "0\n")
        self.assertIn(b"peak unknown", self.command("stack").stdout)

    def test_logical_depth_and_fuel_still_checked(self):
        for branch in ("", "if n == 1 { return down(0) }"):
            self.output(f"""
int panic down(int n) recursion(4) {{
    if n <= 0 {{ return 17 }}
    {branch}
    become down(n - 1)
}}
match down(4) {{ panic(e) => print(e) }}
print(down(3))
""", "RecursionLimitExceeded\n17\n")
            self.assertIn("rt_tail_depth", self.listing())
        self.output("""
int err(TooDeep) forever() recursion(10) { become forever() }
match forever() { err(e) => print(e) }
int err panic step(int n) { if n <= 0 { return 10 }; become step(n - 1) }
run() { apply (budget=Fuel(5)) { print(step(20)) } }
match run() { err(OverBudget e) => print(e) }
""", "TooDeep\nOverBudget\n")

    def test_stack_ceiling_exactly_guards_cross_frame_handoffs(self):
        self.output("""
int panic small(int n) stack(512) { if n <= 0 { return 0 }; become small(n - 1) }
int err panic large(int n) { int x[1000]; x[0] = n; return x[0] }
int err panic first(int n) { become large(n) }
int err panic start(int n) stack(3072) { return first(n) }
print(small(1000000))
match start(9) { panic(e) => print(e) }
print(first(9))
""", "0\nStackOverflow\n9\n")

    def test_pins_in_self_and_sibling_calls(self):
        program = """leaf(int x) { return x + 1 }
relay(int a, int b) {
    saved0 int x = b
    saved1 int y = a
    saved2 int z = x + y
    become leaf(z)
}
print(relay(19, 22))
"""
        self.output(program, "42\n")
        self.output(program + "print([1])", "42\n[1]\n")
        code = body(self.listing(), "relay")
        for name in ("ebx", "r12d", "r13d"):
            self.assertIn(name, code)

    def test_branch_expansion_and_inactive_target(self):
        self.output("""
int panic tree(int n, int x, int y) {
    if unlikely(n <= 0) { return x * 19 + y }
    if unlikely(x < 0) { become tree(n - 1, x + y, y - x) }
    become tree(n - 1, y, x - y)
}
int panic path(int n, int x, int y) {
    if unlikely(n <= 0) { become leaf(x, y) }
    become path(n - 1, y, x - y)
}
int panic leaf(int x, int y) { return x * 19 + y }
print(tree(8, 2, 3), path(8, 2, 3))
""", "-63 -643\n")
        self.assertEqual(self.listing(), self.listing("--no-cache"))
        self.output("""
int panic split_it(int n) {
    unroll(3) for i in 0..5 {
        if n == i { return n }
        if i == 5 { become split_it(n - 3) }
    }
    return -1
}
print(split_it(300000))
""", "3\n")
        self.output("""
int panic run(int n) {
    if false { become dead(n) }
    if n <= 0 { return 0 }
    become run(n - 1)
}
int dead(int x) { return popcount(x) }
print(run(20))
""", "0\n")
        self.command("build")
        self.assertNotIn(b"UnsupportedCpu", (self.work / "main").read_bytes())

    def test_preconditions_ranges_failure_cleanup_and_retry(self):
        self.output("""
int panic f(int x) requires x >= 0 { if x == 0 { return x }; become f(x - 2) }
int panic read_next(list(int) xs, int n) {
    x = xs[n]
    if x <= 0 { return x }
    become read_next(xs, n + 1)
}
match f(3) { panic(e) => print(e) }
match read_next([1, 2, 3], 0) { panic(e) => print(e) }
print(read_next([1, 2, -3], 0))
""", "PreconditionFailed\nOutOfBounds\n-3\n")
        self.output("""
int panic one(int x) { become two(x) }
int panic two(int x) { if x == 3 { panic("stop") }; return x + 1 }
match one(3) { panic(e) => print(e) }
print(one(8))
""", "stop\n9\n")

    def test_preserves_logical_entries_in_coverage_and_query(self):
        self.source("""int panic n(int x) {
    if x <= 0 { return x }
    become n(x - 1)
}
test "tail" { assert n(10) == 0 }
""")
        rows = json.loads(self.command("cover", "--format=json").stdout)["coverage"]
        counts = {(r["kind"], r["outcome"]): r["hits"] for r in rows if r["name"] == "n"}
        self.assertEqual(counts["instance", ""], 11)
        self.assertEqual(counts["call", "tail"], 10)
        self.assertEqual(counts["result", "ok"], 1)
        self.source(self.parity + "print(even(3))")
        query = "select caller,callee,dynamic from calls"
        calls = json.loads(self.command("query", "--format=json", query).stdout)
        self.assertIn({"caller": "even", "callee": "odd", "dynamic": False}, calls)

    def test_from_worker_and_c_exports(self):
        self.output(self.parity + "t = thread.start(odd, 100001)\nprint(join(t))", "true\n")
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        self.source(self.parity.replace("bool", "int").replace("false", "0").replace("true", "1"))
        (self.work / "caller.c").write_text("""#include "libparity.h"
int main(void) {
    for (int i = 0; i < 800; ++i)
        if (odd(i) != (i & 1) || even(i) != !(i & 1)) return 1;
    if (!odd(100001) || !even(100002)) return 2;
    return 0;
}
""")
        for mode, suffix in (("archive", "a"), ("shared", "so")):
            lib = "libparity." + suffix
            self.command("build", "--lib", mode, "main.q", "-o", lib)
            subprocess.run(["cc", "-std=c17", "-Werror", "caller.c", "./" + lib, "-o", "caller"],
                           cwd=self.work, timeout=15, check=True)
            subprocess.run(["./caller"], cwd=self.work, timeout=5, check=True)

    def test_cannot_skip_linear_duties(self):
        resource = """
linear(fail=dispose) struct Handle { int x }
dispose(Handle h) { _ = destruct h }
exit_now() { panic("end") }
"""
        self.reject(resource + "relay() { a = Handle(3); become exit_now() }\nrelay()", "not ended")
        self.reject(resource + "relay() { a = Handle(3); become dispose(a) }\nrelay()", "linear or borrowed")
        self.output(resource + "relay() { a = Handle(3); dispose(a); become exit_now() }\n"
                    "match relay() { panic(e) => print(e) }", "end\n")

    def test_reject_non_tail_shapes(self):
        for source, message in [
            ("f() { become }", "call in tail position"),
            ("f(x) { become g(x) + 1 }", "call in tail position"),
            ("f(x) { return become g(x) }", "only valid as a tail statement"),
            ("f(x) { a = become g(x) }", "only valid as a tail statement"),
            ("f(x) { become abs(x) }\nprint(f(1))", "direct call"),
            ("f(x) { become g(x); return 2 }\ng(x) { return x }\nprint(f(1))", "unreachable statement"),
            ("int child(int x) { return x }\nint f(int x) ensures result > 0 { become child(x) }", "postcondition"),
            ("f(x) { apply(alloc=arena) { become g(x) } }\ng(x) { return x }\nprint(f(3))", "protected scope"),
            ("f(x) { become g(x) }\ninline g(x) { return x }\nprint(f(3))", "inline target"),
            ("inline f(x) { become g(x) }\ng(x) { return x }\nprint(f(3))", "inline function"),
            ("f(x) { become g(x) }\ng(int ...xs) { return xs.len() }\nprint(f(3))", "variadic"),
            ("f(x) stack(500) { become g(x) }\ng(x) { return x }\nprint(f(3))", "resource limit"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_sibling_typed_packet_does_not_widen_semantic_effects(self):
        self.source("""struct A { int n }
struct B { long x; long y }
noinline int err(A) panic leaf(int n) {
    if n==1 { return err(A(n)) }
    return n
}
noinline int panic plain(int n) { return n+1 }
noinline int err(A | B) panic top(int n) {
    if n==2 { return err(B(n,222)) }
    if n==3 { become plain(n) }
    become leaf(n)
}
for n in 0..4 {
    match top(n) { ok(v)=>print("top",v) err(A a)=>print("A",a.n) err(B b)=>print("B",b.x,b.y) err(e)=>print(e) panic(p)=>print(p) }
    match leaf(n) { ok(v)=>print("leaf",v) err(A a)=>print("A",a.n) err(e)=>print(e) panic(p)=>print(p) }
    print(plain(n))
}
""")
        expected = b"top 0\nleaf 0\n1\nA 1\nA 1\n2\nB 2 222\nleaf 2\n3\ntop 4\nleaf 3\n4\ntop 4\nleaf 4\n5\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.assertIn(b"\nrt_native_outcome_tail_begin:", self.command("build", "--asm", "--no-cache").stdout)
        self.assertEqual(self.command("run", "--no-cache").stdout, expected)

    def test_sibling_tail_moves_owned_failure_payloads(self):
        self.source("""struct Bad { str text; int code }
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
for code in 0..3 {
    match even(100000,code) { ok(v)=>print("even",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) panic(p)=>print(p) }
    match odd(100000,code) { ok(v)=>print("odd",v) err(Bad b)=>print("bad",b.text,b.code) err(Wide w)=>print("wide",w.values,w.n) err(e)=>print(e) panic(p)=>print(p) }
}
""")
        self.assertEqual(self.command("run").stdout, b"even 20\nodd 10\nbad dynamic 1 1\nbad static 1\nwide [3, 4, 2] 888\nwide [1, 2, 2] 999\neven 23\nodd 13\n")

    typed = """struct Odd { int n }
struct Even { int n; int twice; str label }
struct Halt { long code }
noinline int err(Odd | Even) panic(Halt | IntegerOverflow) odd(int n) {
    if n == 0 { return err(Odd(n)) }
    if n == 100 { return 7 }
    if n == 77 { panic(Halt((long) n * 1000)) }
    become even(n - 1, n, n + 1, n + 2)
}
noinline int err(Odd | Even) panic(Halt | IntegerOverflow) even(int n, int a, int b, int c) {
    if n == 0 { return err(Even(a, b + c, "even")) }
    become odd(n - 1)
}
show(int n) {
    match odd(n) {
        ok(v) => print("ok", v)
        err(Odd e) => print("odd", e.n)
        err(Even e) => print("even", e.n, e.twice, e.label)
        panic(Halt h) => print("halt", h.code)
    }
}
for n in [40, 41, 98, 5000, 79, 100] { show(n) }
"""

    def test_typed_failures_return_through_sibling_jumps(self):
        self.output(self.typed, "odd 0\neven 1 5 even\nodd 0\nok 7\nhalt 77000\nok 7\n")
        first = self.listing()
        for name in ("odd", "even"):
            self.assertIn("<rt_native_outcome_tail_begin>", body(first, name))
        self.assertNotIn(b"unknown", self.command("stack").stdout)
        images = []
        for args in ("-j1", "-j4", "--no-cache"):
            self.command("build", args)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        self.output("""
struct TooDeep { int level; str why }
noinline int err(TooDeep) panic sink(int n) {
    if n == -5 { return err(TooDeep(n, "sank")) }
    become sink(n - 1)
}
match sink(100000) {
    ok(v) => print(v)
    err(TooDeep e) => print(e.level, e.why)
}
""", "-5 sank\n")

    def test_typed_owned_payload_outlives_every_frame_in_the_chain(self):
        self.output("""
struct Bad { str text; list(int) seen }
noinline str err(Bad | OutOfMemory) panic left(list(int) xs, str s, int n) {
    if n == 0 { return err(Bad(s + "!", xs)) }
    if n == 9 { return s + "." }
    xs.append(n)
    become right(n - 1, s + "l", xs)
}
noinline str err(Bad | OutOfMemory) panic right(int n, str s, list(int) xs) {
    if n == 0 { return err(Bad(s + "?", xs)) }
    become left(xs, s + "r", n - 1)
}
show(int n) {
    match left([1, 2], "s", n) {
        ok(v) => print("ok", v)
        err(Bad b) => print(b.text, b.seen)
        err(_) => print("other")
    }
}
for n in [0, 1, 6, 11] { show(n) }
""", "s! [1, 2]\nsl? [1, 2, 1]\nslrlrlr! [1, 2, 6, 4, 2]\nok slr.\n")

    def test_native_collection_tail_generations_use_bounded_heap(self):
        self.source("""struct Bad { str text; list(int) seen }
noinline str err(Bad | OutOfMemory) panic left(list(int) xs, str s, int n) {
    if n == 0 { return err(Bad(s + "!", xs)) }
    xs[0] += 1
    become right(n - 1, s + "", xs)
}
noinline str err(Bad | OutOfMemory) panic right(int n, str s, list(int) xs) {
    if n == 0 { return s + "?" }
    xs[1] += 1
    become left(xs, s + "", n - 1)
}
show(int n) heap(128) {
    match left([1, 2], "s", n) { ok(v)=>print("ok",v) err(Bad b)=>print(b.text,b.seen) err(_)=>print("other") }
}
for n in [100000,100001] { show(n) }
""")
        expected = b"s! [50001, 50002]\nok s?\n"
        self.assertEqual(self.command("run", "--no-cache").stdout, expected)
        self.assertEqual(self.command("run").stdout, expected)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_native_collection_outcome_tail_begin:", listing)
        self.assertNotIn(b"\nrt_tail_leave:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.assertNotIn(b"\nrt_retain_reference:", listing)
        self.source("""struct Bad { str text; list(int) seen }
noinline str err(Bad | OutOfMemory) panic left(list(int) xs, str s, int n) {
    if n == 0 { return err(Bad(s + "!", xs)) }
    xs[0] += 1
    become right(n - 1, s + "", xs)
}
noinline str err(Bad | OutOfMemory) panic right(int n, str s, list(int) xs) {
    if n == 0 { return s + "?" }
    xs[1] += 1
    become left(xs, s + "", n - 1)
}
show(int n) heap(64) {
    match left([1, 2], "s", n) { ok(v)=>print("ok",v) err(Bad b)=>print(b.text,b.seen) err(_)=>print("other") }
}
for n in [10,11] { show(n) }
""")
        self.assertEqual(self.command("run", "--no-cache").stdout, b"other\nother\n")

    def test_collection_tail_works_with_scalar_only_error_payload(self):
        self.output("""struct Failure { int value }
noinline int err(Failure|OutOfMemory) panic one(list(int) xs,int n) {
 if n==0 { return err(Failure(xs[0])) }
 xs[0]+=1
 become two(n-1,xs)
}
noinline int err(Failure|OutOfMemory) panic two(int n,list(int) xs) {
 if n==0 { return xs[0] }
 xs[0]+=2
 become one(xs,n-1)
}
for n in [100,101] { match one([0],n) { ok(v)=>print(v) err(Failure f)=>print(f.value) err(_)=>print("other") } }
""", "150\n151\n")
        self.output("""struct Failure { int value }
noinline str err(Failure|OutOfMemory) panic one(str s,int n) {
 if n==0 { if s=="no" {return err(Failure(n))}; return s + "!" }
 become two(n-1,s+"")
}
noinline str err(Failure|OutOfMemory) panic two(int n,str s) {
 if n==0 { return s+"?" }
 become one(s+"",n-1)
}
for n in [100,101] { match one("yes",n) { ok(v)=>print(v) err(Failure f)=>print(f.value) err(_)=>print("other") } }
""", "yes!\nyes?\n")

    def test_typed_chain_shares_rows_with_direct_callers(self):
        self.output("""
struct A { int n }
struct B { long x; long y }
struct C { str s; long z }
noinline int err(A) leaf(int n) {
    if n == 3 { return err(A(n)) }
    return n
}
noinline int err(A | B) middle(int n, int k) {
    if n == 4 { return err(B((long) n, (long) k)) }
    become leaf(n)
}
noinline int err(A | B | C) panic top(int n) {
    if n == 5 { return err(C("five", (long) 5)) }
    become middle(n, n * 2)
}
noinline int err(C) other(int n) {
    if n == 6 { return err(C("six", (long) 6)) }
    return n
}
int err(A | B | C) panic pick(int n) { return top(n) + other(n) }
show(int n) {
    match pick(n) {
        ok(v) => print("ok", v)
        err(A a) => print("A", a.n)
        err(B b) => print("B", b.x, b.y)
        err(C c) => print("C", c.s, c.z)
    }
    match leaf(n) {
        ok(v) => print("leaf", v)
        err(A a) => print("leaf A", a.n)
    }
}
for n in 1..6 { if n != 2 { show(n) } }
""", "ok 2\nleaf 1\nA 3\nleaf A 3\nB 4 8\nleaf 4\nC five 5\nleaf 5\nC six 6\nleaf 6\n")

    def test_typed_failure_must_be_declared_along_the_chain(self):
        source = """
struct A { int n }
struct B { int n }
noinline int err(A | B) leaf(int n) { if n < 0 { return err(B(n)) }; return err(A(n)) }
int err(A) relay(int n) { become leaf(n) }
match relay(1) {
    ok(v) => print(v)
    err(A a) => print(a.n)
}
"""
        self.reject(source, "undeclared error type B")

    def test_typed_failure_reaches_a_test_root_through_a_jump(self):
        self.source(self.typed.split("show(int n)", 1)[0] + """
test "typed tail" {
    match odd(41) {
        ok(v) => assert v == 0
        err(Even e) => assert e.twice == 5
        err(Odd o) => assert o.n == 1
        panic(Halt h) => assert h.code == 1
    }
}
test "uncaught typed tail" { odd(2) }
""")
        run = self.command("test", status=1)
        self.assertIn(b"PASS typed tail", run.stdout)
        self.assertIn(b"FAIL uncaught typed tail", run.stdout)
        self.assertIn(b"Odd", run.stderr)
