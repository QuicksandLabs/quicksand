import resource
import subprocess

from support import CompilerCase


class TypedOutcomes(CompilerCase):
    def outputs(self, samples, targets=("v1", "v3")):
        for target in targets:
            for stdin, expected in samples.items():
                with self.subTest(target=target, stdin=stdin):
                    self.assertEqual(self.command("run", "--target=" + target, stdin=f"{stdin}\n".encode()).stdout,
                                     expected.encode())

    def solved(self, *names):
        report = self.command("lower", "--inference-all").stdout.decode()
        for name in names:
            self.assertRegex(report, rf"(?m)^{name}: algebraic result ")

    def identical_builds(self):
        binaries = []
        for arguments in (("--no-cache", "-j1"), ("--no-cache", "-j4"), ("-j1",), ("-j4",)):
            self.command("build", *arguments)
            binaries.append((self.work / "main").read_bytes())
        self.assertEqual(len(set(binaries)), 1)

    def test_parent_pattern_matches_subclasses(self):
        self.source("""class Fault { int code }
class Timeout extends Fault { int delay }
class Refused extends Fault { double load }
int err(Fault | Timeout | Refused) serve(int n) {
    if n == 1 { return err(Fault(4)) }
    if n == 2 { return err(Timeout(5, 60)) }
    if n == 3 { return err(Refused(6, 0.5)) }
    return n
}
n = read_int(stdin)
print(match serve(n) { ok(v) => v err(Fault e) => e.code * 10 })
print(match serve(n) { ok(v) => v err(Timeout e) => e.delay err(Fault e) => e.code * 10 })
print(match serve(n) { ok(v) => v err(Fault _) => -1 })
""")
        self.outputs({0: "0\n0\n0\n", 1: "40\n40\n-1\n", 2: "50\n60\n-1\n", 3: "60\n60\n-1\n"})
        self.identical_builds()

    def test_failures_leave_a_handler_arm_that_may_not_resume(self):
        self.source("""struct Denied {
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
attempt(read_int(stdin), 9)
""")
        lines = ["step 1 -20", "inside 2 Denied(code=2)", "inside 3 three", "inside 4 OutOfMemory", "panic 5 five",
                 "panic 6 DivisionByZero", "step 7 100", "left"]
        self.outputs({n: "\n".join(lines[n - 1:]) + "\n" for n in range(1, 9)})
        self.identical_builds()

    def test_a_panicking_rollback_replaces_the_failure_it_interrupts(self):
        for call in ("noinline", "inline"):
            self.source(f"""struct Broken {{ int at }}
struct Named {{ int at; str why }}
linear(commit, fail=rollback) struct Tx {{ int id }}
commit(Tx t) {{ id = destruct t; assert id < 9 }}
rollback(Tx t) {{
    id = destruct t
    if (id == 3) {{ panic("rollback") }}
    match print("rollback", id) {{ err(_) => {{}} }}
}}
noinline int err(Broken | Named | OutOfMemory) check(int i) {{
    if i == 2 {{ return err(Broken(i)) }}
    if i == 4 {{ return err(Named(i, "four" + str(i))) }}
    return i
}}
{call} int err(Broken | Named | OutOfMemory) panic step(int i, int id) {{
    let tx = Tx(id)
    let v = check(i)
    commit(tx)
    return v
}}
let i = read_int(stdin)
for id in [1, 3, 1] {{
    match step(i, id) {{
        ok(v) => print("ok", v)
        err(Broken b) => print("broken", b.at)
        err(Named n) => print("named", n.at, n.why)
        err(OutOfMemory) => print("memory")
        panic(p) => print("panic", p)
    }}
}}
""")
            with self.subTest(call=call):
                self.outputs({1: "ok 1\nok 1\nok 1\n",
                              2: "rollback 1\nbroken 2\npanic rollback\nrollback 1\nbroken 2\n",
                              4: "rollback 1\nnamed 4 four4\npanic rollback\nrollback 1\nnamed 4 four4\n"})
                self.identical_builds()

    def test_unmatched_sibling_keeps_its_type_and_payload(self):
        self.source("""class Fault { int code }
class Timeout extends Fault { int delay }
class Refused extends Fault { double load }
int err(Timeout | Refused) serve(int n) {
    if n == 1 { return err(Timeout(5, 60)) }
    if n == 2 { return err(Refused(6, 0.5)) }
    return n
}
int err(Refused) patient(int n) {
    return match serve(n) { ok(v) => v err(Timeout e) => e.delay }
}
n = read_int(stdin)
print(match patient(n) { ok(v) => (double)v err(Fault e) => (double)e.code })
print(match patient(n) { ok(v) => (double)v err(Refused e) => e.load })
""")
        self.outputs({0: "0.0\n0.0\n", 1: "60.0\n60.0\n", 2: "6.0\n0.5\n"})

    def test_pattern_after_its_parent_is_unreachable(self):
        source = """class Fault { int code }
class Timeout extends Fault { int delay }
int err(Fault | Timeout) serve(int n) {
    if n == 1 { return err(Fault(4)) }
    if n == 2 { return err(Timeout(5, 60)) }
    return n
}
print(match serve(1) { ok(v) => v err(FIRST _) => 1 err(SECOND _) => 2 })
"""
        self.output(source.replace("FIRST", "Timeout").replace("SECOND", "Fault"), "2\n")
        self.reject(source.replace("FIRST", "Fault").replace("SECOND", "Timeout"),
                    "unreachable outcome pattern, 'Fault' already matches 'Timeout'")
        self.reject(source.replace("FIRST", "Fault").replace("SECOND", "Fault"), "duplicate outcome pattern")

    def test_mutual_recursion_shares_every_failure_type(self):
        self.source("""struct Odd { int at }
struct Even { int at; double weight }
even(int n) {
    if n == 0 { return 0 }
    if n == 7 { return err(Even(n, 1.5)) }
    return odd(n - 1)
}
odd(int n) {
    if n == 0 { return 1 }
    if n == 8 { return err(Odd(n)) }
    return even(n - 1)
}
n = read_int(stdin)
print(match even(n) { ok(v) => v err(Even e) => e.at + 100 err(Odd e) => e.at + 200 })
print(match odd(n) { ok(v) => v err(Odd e) => e.at + 200 err(Even e) => e.at + 100 })
""")
        self.outputs({0: "0\n1\n", 3: "1\n0\n", 7: "107\n0\n", 8: "0\n208\n", 9: "208\n0\n"})
        self.identical_builds()

    def test_binding_holds_the_exact_remaining_type(self):
        self.source("""struct Missing { int code }
struct Busy { double load; int code }
int err(Missing | Busy) serve(int n) {
    if n == 1 { return err(Missing(11)) }
    if n == 2 { return err(Busy(2.5, 7)) }
    return n
}
n = read_int(stdin)
print(match serve(n) { ok(v) => v err(e) => e.code })
print(match serve(n) { ok(v) => str(v) err(e) => f"<{e}>" })
print(match serve(n) { ok(v) => (double)v err(Missing e) => (double)e.code err(e) => e.load })
match serve(n) {
    ok(v) => { print("ok", v) }
    err(e) => { print("failed", e) }
}
""")
        self.outputs({0: "0\n0\n0.0\nok 0\n",
                      1: "11\n<Missing(code=11)>\n11.0\nfailed Missing(code=11)\n",
                      2: "7\n<Busy(load=2.5, code=7)>\n2.5\nfailed Busy(load=2.5, code=7)\n"})
        asm = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"<rt_fail_owned_header>", b"<rt_fail_move_header>", b"<rt_fail_static_header>"):
            self.assertNotIn(helper, asm)
        self.identical_builds()

    def test_binding_covers_typed_text_and_builtin_failures(self):
        self.source("""struct Missing { int code }
serve(int n) {
    list(int) seen = []
    seen.append(n)
    if n == 1 { return err(Missing(11)) }
    if n == 2 { return err("text " + str(n)) }
    if n == 3 { return err("plain") }
    return seen.len()
}
n = read_int(stdin)
print(match serve(n) { ok(v) => str(v) err(e) => f"<{e}>" })
print(match serve(n) { ok(v) => v err(Missing e) => e.code err(OutOfMemory _) => -1 err(e) => e.len() })
""")
        self.outputs({0: "1\n1\n", 1: "<Missing(code=11)>\n11\n", 2: "<text 2>\n6\n", 3: "<plain>\n5\n"})
        self.solved("serve")

    def test_text_binding_has_no_payload_fields(self):
        source = """struct Missing { int code }
serve(int n) {
    list(int) seen = []
    seen.append(n)
    if n == 1 { return err(Missing(11)) }
    return seen.len()
}
n = read_int(stdin)
print(match serve(n) { ok(v) => v ARMS })
"""
        self.reject(source.replace("ARMS", "err(e) => e.code"), "expected a tuple or record receiver")
        self.source(source.replace("ARMS", "err(OutOfMemory _) => -1 err(e) => e.code"))
        self.outputs({0: "1\n", 1: "11\n"})

    def test_binding_forwards_the_original_payload(self):
        self.source("""struct Missing { int code }
struct Busy { double load; int code }
int err(Missing | Busy) serve(int n) {
    if n == 1 { return err(Missing(11)) }
    if n == 2 { return err(Busy(2.5, 7)) }
    return n
}
int err(Missing | Busy) relay(int n) {
    return match serve(n) {
        ok(v) => v
        err(e) => err(e)
    }
}
int err(Busy) partial(int n) {
    return match relay(n) {
        ok(v) => v
        err(Missing e) => e.code
        err(e) => err(e)
    }
}
n = read_int(stdin)
print(match partial(n) { ok(v) => (double)v err(Busy e) => e.load })
""")
        self.outputs({0: "0.0\n", 1: "11.0\n", 2: "2.5\n", 3: "3.0\n"})

    def test_binding_infers_its_result_without_a_fallback(self):
        self.source("""struct Missing { int code }
struct Busy { double load; int code }
same(value) { return value }
serve(int n) {
    if n == 1 { return err(Missing(11)) }
    if n == 2 { return err(Busy(2.5, 7)) }
    return n
}
code(int n) { return match serve(n) { ok(v) => v err(e) => e.code } }
shown(int n) { return match serve(n) { ok(v) => str(v) err(e) => f"<{e}>" } }
relay(int n) { return match serve(n) { ok(v) => v err(Missing e) => e.code + 100 err(e) => err(e) } }
last(int n) { return match relay(n) { ok(v) => v err(Busy e) => e.code } }
only(int n) { return match relay(n) { ok(v) => Busy(0.5, v) err(e) => same(e) } }
n = read_int(stdin)
print(code(n), shown(n), last(n), only(n).load)
""")
        self.outputs({0: "0 0 0 0.5\n", 1: "11 <Missing(code=11)> 111 0.5\n", 2: "7 <Busy(load=2.5, code=7)> 7 2.5\n"})
        self.solved("serve", "code", "shown", "relay", "last", "only")

    def test_generic_payload_is_bound_per_instance(self):
        self.source("""struct Missing { int code }
struct Busy { int code; double load }
fail(e, int n) {
    if n > 0 { return err(e) }
    return n
}
code(e, int n) { return match fail(e, n) { ok(v) => v err(x) => x.code } }
n = read_int(stdin)
print(code(Missing(3), n), code(Busy(4, 0.5), n))
""")
        self.outputs({0: "0 0\n", 1: "3 4\n"})
        self.solved("fail", "code")

    def test_panic_binding_holds_payloads_and_builtin_text(self):
        self.source("""struct Broken { int code }
int panic(Broken | IntegerOverflow) step(int n) {
    if n == 1 { panic(Broken(11)) }
    return n + 1
}
n = read_int(stdin)
print(match step(n) { ok(v) => str(v) panic(p) => f"{p}" })
print(match step(n) { ok(v) => v panic(Broken p) => p.code panic(p) => p.len() })
""")
        self.outputs({0: "1\n1\n", 1: "Broken(code=11)\n11\n", 2147483647: "IntegerOverflow\n15\n"})

    def test_nested_matches_and_captures_keep_the_binding_type(self):
        self.source("""struct Missing { int code }
struct Busy { double load; int code }
int err(Missing | Busy) serve(int n) {
    if n == 1 { return err(Missing(11)) }
    if n == 2 { return err(Busy(2.5, 7)) }
    return n
}
n = read_int(stdin)
total = 0
for i in 0..3 {
    match serve(i) {
        ok(v) => { total += v }
        err(e) => {
            add = (int x) { return x + e.code }
            total += add(100)
            match serve(n) {
                ok(w) => { total += w }
                err(inner) => { total += inner.code * e.code }
            }
        }
    }
}
print(total)
""")
        self.outputs({0: "221\n", 1: "419\n", 2: "347\n"})

    def test_unread_and_unused_bindings(self):
        source = """struct Missing { int code }
struct Busy { double load; int code }
int err(Missing | Busy) serve(int n) {
    if n == 1 { return err(Missing(11)) }
    if n == 2 { return err(Busy(2.5, 7)) }
    return n
}
n = read_int(stdin)
print(match serve(n) { ok(v) => v err(NAME) => -9 })
"""
        self.source(source.replace("NAME", "_"))
        self.outputs({0: "0\n", 1: "-9\n", 2: "-9\n"})
        self.assertNotIn(b"unused", self.command("check").stderr)
        self.source(source.replace("NAME", "e"))
        self.outputs({0: "0\n", 1: "-9\n", 2: "-9\n"})
        self.assertIn(b"unused variable 'e'", self.command("check").stderr)

    def test_late_allocation_failure_is_never_read_as_a_payload(self):
        samples = {
            "fixed": """make(int n) {
    int xs[3] = [n, 7, 2]
    if n == 1 { return err(Missing(11)) }
    return xs
}
n = read_int(stdin)
print(match make(n) { ok(v) => v[1] err(e) => e.code })
""",
            "rest": """make(int n, int ...xs) {
    if n == 1 { return err(Missing(11)) }
    return xs
}
n = read_int(stdin)
print(match make(n, 7, 2, 3) { ok(v) => v[0] err(e) => e.code })
"""}
        limit = lambda: resource.setrlimit(resource.RLIMIT_AS, (8 << 20, 8 << 20))
        for name, text in samples.items():
            with self.subTest(name=name):
                self.source("struct Missing { int code }\n" + text)
                self.outputs({0: "7\n", 1: "11\n"})
                self.command("build")
                result = subprocess.run([self.work / "main"], input=b"0\n", capture_output=True,
                                        timeout=10, preexec_fn=limit)
                self.assertEqual((result.returncode, result.stdout), (1, b""))
                self.assertRegex(result.stderr, rb"^err at line \d+: OutOfMemory\n$")

    def test_builtin_failures_are_constructed_by_name(self):
        self.source("""struct Gone { str name }
int err(OutOfMemory | Gone) take(int n) {
    if n == 1 { err(OutOfMemory()) }
    if n > 3 { err(Gone("g" + str(n))) }
    return n
}
int err(Denied) panic(OutOfBounds) pick(int n) {
    match take(n) {
        ok(v) => return v
        err(OutOfMemory _) => err(Denied())
        err(Gone g) => { if g.name.len() > 1 { panic(OutOfBounds()) } err(Denied()) }
    }
}
inferred(int n) {
    if n > 3 { return err(InvalidInteger()) }
    if n > 2 { panic(DivisionByZero()) }
    return n
}
n = read_int(stdin)
match pick(n) {
    ok(v) => print("ok", v)
    err(Denied _) => print("denied")
    panic(p) => print("panic", p)
}
match inferred(n) {
    ok(v) => print("ok", v)
    err(e) => print("err", e)
    panic(DivisionByZero _) => print("zero")
}
""")
        self.outputs({1: "denied\nok 1\n", 2: "ok 2\nok 2\n", 3: "ok 3\nzero\n",
                      7: "panic OutOfBounds\nerr InvalidInteger\n"})
        self.fails("f(int n) {\n    if n == 0 { err(InvalidInteger()) }\n    return n\n}\nprint(f(0))\n",
                   "line 2: InvalidInteger", "err")

    def test_builtin_type_can_be_raised_in_the_other_family(self):
        self.source("""int err(IntegerOverflow | InvalidInteger) panic(OutOfMemory | OutOfBounds) pick(int n) {
    if n == 1 { err(IntegerOverflow()) }
    if n == 2 { err(InvalidInteger()) }
    if n == 3 { panic(OutOfMemory()) }
    if n == 4 { panic(OutOfBounds()) }
    return n
}
show(int n) {
    match pick(n) {
        ok(v) => print("ok", v)
        err(IntegerOverflow _) => print("err overflow")
        panic(OutOfMemory _) => print("panic memory")
        err(e) => print("err", e)
        panic(p) => print("panic", p)
    }
}
n = read_int(stdin)
for i in 0..n { show(i) }
""")
        self.outputs({5: "ok 0\nerr overflow\nerr InvalidInteger\npanic memory\npanic OutOfBounds\nok 5\n"})
        self.fails("f(int n) {\n    if n == 0 { panic(OutOfMemory()) }\n    return n\n}\nprint(f(0))\n",
                   "line 2: OutOfMemory", "panic")

    def test_declared_type_or_function_hides_a_builtin_failure_name(self):
        self.source("""struct Denied { int n }
int err(Denied) check(int n) {
    if n > 3 { err(Denied(n)) }
    return n
}
OutOfBounds(int n) { return Denied(n + 1) }
made(int n) {
    if n > 3 { err(OutOfBounds(n)) }
    return n
}
n = read_int(stdin)
print(match check(n) { ok(v) => v err(Denied d) => d.n * 10 })
print(match made(n) { ok(v) => v err(d) => d.n * 10 })
""")
        self.outputs({2: "2\n2\n", 7: "70\n80\n"})

    def test_subtype_catch_destroys_unbound_native_owned_fields(self):
        self.source("""class Fault { int code; str label }
class Timeout extends Fault { str details; int delay }
class Refused extends Fault { int why }
noinline int err(Fault | Timeout | Refused | OutOfMemory) serve(int n) {
    if n == 1 { return err(Fault(4, "fault")) }
    if n == 2 { return err(Timeout(5, f"label {n}", f"detail {n}", 60)) }
    if n == 3 { return err(Refused(6, "fixed", 9)) }
    return n
}
int err panic run(int n) heap(32768) {
    total = 0
    for i in 0..2000 {
        match serve(n) {
            ok(v) => total += v
            err(Fault e) => total += e.code + e.label.len()
            err(e) => print(e)
        }
    }
    return total
}
print(run(read_int(stdin)))
""")
        self.outputs({1: "18009\n", 2: "24012\n", 3: "22011\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

    def test_explicit_memory_failure_is_not_an_allocation_effect(self):
        self.source("""pure int err(OutOfMemory) failed(int n) heap(0, static) {
    if n > 0 { err(OutOfMemory()) }
    return n
}
noinline pure int err(OutOfMemory) forward(int n) heap(0, static) { return failed(n) }
n = read_int(stdin)
match forward(n) { ok(v) => print(v) err(OutOfMemory _) => print("reason only") }
""")
        self.outputs({0: "0\n", 1: "reason only\n"})
        layout = self.command("layout").stdout
        self.assertNotIn(b"possible allocation", layout)
