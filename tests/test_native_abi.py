import os
import random
import re
import shutil
import struct
import subprocess

from support import CompilerCase


def body(listing, name):
    return re.split(r"(?m)^\S+:$", listing.split(name + ":\n", 1)[1], 1)[0]


def mixed(count):
    values = [(-j if j % 4 == 0 else j + 0.25 if j % 4 == 1 else j + 0.5 if j % 4 == 2 else j)
              for j in range(1, count + 1)]
    types = (["float", "double", "uint64", "int64"] * 16)[:count]
    params = ", ".join(f"{ty} x{j}" for j, ty in enumerate(types))
    total = " + ".join(f"(double)x{j} * {j + 1}.0" for j in range(count))
    args = ", ".join(map(str, values))
    source = f"kernel({params}) {{return {total}}}\nrelay() {{return kernel({args})}}\nprint(relay())"
    return source, types, values, sum((j + 1) * v for j, v in enumerate(values))


class ScalarCallingConvention(CompilerCase):
    def listing(self, target="v1"):
        code = self.command("build", "--asm", "--target=" + target).stdout.decode()
        file = (self.work / "main").read_bytes()
        self.assertEqual(struct.unpack_from("<H", file, 56)[0], 2)
        return code

    def test_typed_outcome_payloads_return_in_registers_and_native_storage(self):
        source = """
struct BadOffset { int offset }
struct RetryLater { int delay }
struct EmptyError {}
struct Info { int8 low; uint16 high; float f }
struct WideError { int64 offset; Info info; double real; bool flag }
int? err(BadOffset | RetryLater) produce(int n) {
    if n < 0 { return err(BadOffset(n)) }
    if n == 0 { return err(RetryLater(12)) }
    if n == 2 { return none }
    return n
}
noinline int? err(RetryLater | BadOffset) relay(int n) { return produce(n) }
int err(WideError | EmptyError) wide(int n) {
    if n < 0 { return err(WideError((int64)n, Info((int8)-8,(uint16)4321,1.25),2.5,true)) }
    if n == 0 { return err(EmptyError()) }
    return n
}
int panic(BadOffset) broken(int n) {
    if n < 0 { return panic(BadOffset(n)) }
    return n
}
n=read_int(stdin)
print(match relay(n) {
    ok(v) => v
    none => -1
    err(BadOffset e) => e.offset
    err(RetryLater e) => e.delay
})
match wide(n) {
    ok(v) => { print(v) }
    err(WideError e) => { print(e.offset,e.info.low,e.info.high,e.info.f,e.real,e.flag) }
    err(EmptyError _) => { print("empty") }
}
print(match broken(n) { ok(v) => v; panic(BadOffset e) => e.offset })
"""
        self.source(source)
        samples = ((b"-14\n", b"-14\n-14 -8 4321 1.25 2.5 true\n-14\n"),
                   (b"0\n", b"12\nempty\n0\n"),
                   (b"2\n", b"-1\n2\n2\n"),
                   (b"8\n", b"8\n8\n8\n"))
        for target in ("v1", "v3"):
            for stdin, expected in samples:
                self.assertEqual(self.command("run", "--target="+target, stdin=stdin).stdout, expected)
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            for old in (b"<rt_fail_owned_header>", b"<rt_fail_move_header>", b"<rt_fail_static_header>", b"<rt_reason_view>", b"<rt_format>"):
                self.assertNotIn(old, asm)
            report = self.command("layout", "--target="+target).stdout
            self.assertIn(b"native register tag and payload", report)
            self.assertIn(b"native tag and caller-owned failure payload", report)
            self.assertIn(b"err(BadOffset)   tag 0x8001   4 payload bytes", report)
            original = (self.work / "main").read_bytes()
            self.command("build", "--target="+target)
            self.assertEqual((self.work / "main").read_bytes(), original)
        (self.work / "main").unlink()
        self.reject(source.replace("err(RetryLater | BadOffset) relay", "err(RetryLater) relay"),
                    "undeclared error type BadOffset")

    def test_typed_outcomes_preserve_payloads_across_explicit_limits(self):
        self.source("""struct Bad { int code }
struct Wide { int64 code; int64 extra }
noinline int err(Bad) bounded(int n) heap(0) stack(64KiB) {
    if n<0 {return err(Bad(n))}
    return n
}
noinline int err(Wide) wide(int n) stack(64KiB) heap(0) {
    if n<0 {return err(Wide((int64)n,123456789))}
    return n
}
noinline int err(Bad) panic(RecursionLimitExceeded | IntegerOverflow) recursive(int n) recursion(4) {
    if n<0 {return err(Bad(n))}
    if n==0 {return 7}
    if n==1 {return err(Bad(99))}
    r=recursive(n-1)
    return r
}
noinline int err(Bad) panic(StackOverflow) tiny(int n) stack(1) {
    if n<0 {return err(Bad(n))}
    return n
}
n=read_int(stdin)
print(match bounded(n) {ok(v)=>v;err(Bad e)=>e.code})
match wide(n) {ok(v)=>print(v);err(Wide e)=>print(e.code,e.extra)}
match recursive(n) {ok(v)=>print(v);err(Bad e)=>print(e.code);panic(RecursionLimitExceeded _)=>print("depth")}
match tiny(n) {ok(v)=>print(v);err(Bad e)=>print(e.code);panic(StackOverflow _)=>print("stack")}
noinline int err(Bad | OutOfMemory) limited(int n) heap(0) {
    if n<0 {return err(Bad(n))}
    return str(n).len()
}
match limited(n) {ok(v)=>print(v);err(Bad e)=>print(e.code);err(OutOfMemory _)=>print("heap")}
""")
        for target in ("v1", "v3"):
            for value, expected in (
                (b"-3\n", b"-3\n-3 123456789\n-3\nstack\n-3\n"),
                (b"0\n", b"0\n0\n7\nstack\nheap\n"),
                (b"3\n", b"3\n3\n99\nstack\nheap\n"),
                (b"12\n", b"12\n12\ndepth\nstack\nheap\n"),
            ):
                result = self.command("run", "--target="+target, stdin=value)
                self.assertEqual(result.stdout, expected)
                self.assertEqual(result.stderr, b"")
        self.source("""struct Wide { int64 code; int64 extra }
noinline int err(Wide) panic(RecursionLimitExceeded | IntegerOverflow) recurse(int n) recursion(5) {
    if n==0 {return err(Wide(17,123456789))}
    return recurse(n-1)
}
print(recurse(read_int(stdin)))
""")
        failure = self.command("run", stdin=b"2\n", status=1)
        self.assertEqual(failure.stderr, b"err at line 3: Wide {code=17, extra=123456789}\n")
        self.assertEqual(failure.stdout, b"")

    def test_typed_native_outcomes_with_statically_infallible_cleanup(self):
        source = """linear(close,fail=rollback) struct Ticket { int id }
atomic int cleaned
close(Ticket t) {id=destruct t; cleaned.store(id)}
rollback(Ticket t) {id=destruct t; cleaned.store(id)}
struct Bad {int code}
struct Wide {int64 code;int64 extra}
noinline attempt(int n) {
    t=Ticket(n)
    if n<0 {return err(Bad(n))}
    if n==0 {return panic(Wide(17,42))}
    close(t)
    return n
}
n=read_int(stdin)
match attempt(n) {
    ok(v)=>print(v,cleaned.load())
    err(Bad b)=>print(b.code,cleaned.load())
    panic(Wide w)=>print(w.code,w.extra,cleaned.load())
}
"""
        self.source(source)
        for target in ("v1", "v3"):
            for value, expected in ((b"-3\n", b"-3 -3\n"), (b"0\n", b"17 42 0\n"),
                                    (b"9\n", b"9 9\n")):
                result = self.command("run", "--target="+target, stdin=value)
                self.assertEqual(result.stdout, expected)
                self.assertEqual(result.stderr, b"")
        root = source[:source.index("n=read_int(stdin)")] + "print(attempt(read_int(stdin)))\n"
        self.source(root)
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, b"err at line 9: Bad {code=-3}\n")
        fallible = source.replace("rollback(Ticket t) {id=destruct t; cleaned.store(id)}",
                                  'rollback(Ticket t) {id=destruct t; cleaned.store(id); panic("cleanup")}')
        self.source(fallible[:fallible.index("n=read_int(stdin)")] + "print(attempt(read_int(stdin)))\n")
        for value, expected in ((b"-3\n", b"panic at line 4: cleanup\nsecondary err at line 9: Bad {code=-3}\n"),
                                (b"0\n", b"panic at line 10: Wide {code=17, extra=42}\nsecondary panic at line 4: cleanup\n")):
            result = self.command("run", stdin=value, status=1)
            self.assertEqual(result.stderr, expected)
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")
        caught = fallible.replace("panic(Wide w)=>print(w.code,w.extra,cleaned.load())",
                                  'panic(Wide w)=>print(w.code,w.extra,cleaned.load())\n    panic(_)=>print("cleanup panic")')
        self.source(caught)
        for value, expected in ((b"-3\n", b"cleanup panic\n"), (b"0\n", b"17 42 0\n"), (b"9\n", b"9 9\n")):
            result = self.command("run", stdin=value)
            self.assertEqual(result.stdout, expected)
            self.assertEqual(result.stderr, b"")
        released = fallible.replace("    t=Ticket(n)\n", "    t=Ticket(n)\n    close(t)\n").replace(
            "    close(t)\n    return n", "    return n")
        self.source(released)
        self.assertEqual(self.command("run", stdin=b"-3\n").stdout, b"-3 -3\n")
        typed_cleanup = fallible.replace('panic("cleanup")', 'panic(Bad(id))')
        self.source(typed_cleanup[:typed_cleanup.index("n=read_int(stdin)")] + "print(attempt(read_int(stdin)))\n")
        for value, expected in ((b"-3\n", b"panic at line 4: Bad {code=-3}\nsecondary err at line 9: Bad {code=-3}\n"),
                                (b"0\n", b"panic at line 10: Wide {code=17, extra=42}\nsecondary panic at line 4: Bad {code=0}\n")):
            result = self.command("run", stdin=value, status=1)
            self.assertEqual(result.stderr, expected)
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")

    def test_native_typed_failure_destroyer_nominal_catch_and_owned_field(self):
        source = """linear(close,fail=rollback) struct Ticket {int id}
close(Ticket t) {_=destruct t}
struct Cleanup { str label; int code }
rollback(Ticket t) {
    id=destruct t
    match str(id) {
        ok(label)=>{panic(Cleanup(label,id))}
        err(_)=>{panic("allocation failed")}
    }
}
struct Bad {int code}
noinline attempt(int n) {
    t=Ticket(n)
    if n<0 {return err(Bad(n))}
    close(t)
    return n
}
"""
        self.source(source + "print(attempt(read_int(stdin)))\n")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, b"panic at line 7: Cleanup {label=-3, code=-3}\n"
                         b"secondary err at line 14: Bad {code=-3}\n")
        self.source(source + """match attempt(read_int(stdin)) {
    ok(v)=>print(v)
    panic(Cleanup c)=>print(c.label,c.code)
    err(Bad b)=>print("bad",b.code)
    panic(_)=>print("cleanup failed")
}
""")
        self.assertEqual(self.command("run", stdin=b"-3\n").stdout, b"-3 -3\n")
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")

    def test_native_typed_failure_destroyer_propagates_from_builtin_failure(self):
        source = """linear(close,fail=rollback) struct Ticket {int id}
close(Ticket t) {_=destruct t}
struct Cleanup { int code }
rollback(Ticket t) {id=destruct t;panic(Cleanup(id))}
noinline attempt(int n) {
    t=Ticket(n)
    if n<0 {return err("original")}
    close(t)
    return n
}
"""
        self.source(source + """match attempt(read_int(stdin)) {
    ok(v)=>print(v)
    panic(Cleanup c)=>print("cleanup",c.code)
    err(_)=>print("original")
}
""")
        self.assertEqual(self.command("run", stdin=b"-3\n").stdout, b"cleanup -3\n")
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")
        self.source(source.replace('err("original")', 'panic("original")') + "print(attempt(read_int(stdin)))\n")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, b"panic at line 7: original\nsecondary panic at line 4: Cleanup {code=-3}\n")

    def test_nested_typed_failure_destroyers_preserve_original_cause(self):
        self.source("""struct OuterPanic {int code}
struct InnerPanic {int code}
struct Bad {int code}
linear(close_inner,fail=rollback_inner) struct Inner {int id}
close_inner(Inner t) {_=destruct t}
rollback_inner(Inner t) {id=destruct t;panic(InnerPanic(id))}
linear(close_outer,fail=rollback_outer) struct Outer {int id}
close_outer(Outer t) {_=destruct t}
rollback_outer(Outer t) {
    id=destruct t
    inner=Inner(id)
    if id>=0 {close_inner(inner)}
    panic(OuterPanic(id))
}
noinline attempt(int n) {
    t=Outer(n)
    if n<0 {return err(Bad(n))}
    close_outer(t)
    return n
}
print(attempt(read_int(stdin)))
""")
        failure = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(failure.stderr, b"panic at line 13: OuterPanic {code=-3}\n"
                         b"secondary err at line 17: Bad {code=-3}\n"
                         b"additional cleanup failures\n")
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")

    def test_native_typed_secondary_survives_ordinary_cleanup_calls(self):
        source = """linear(close,fail=rollback) struct Ticket { int id }
close(Ticket t) {_=destruct t}
noinline fail_cleanup(int n) {if n<0 {panic("cleanup negative")};panic("cleanup")}
rollback(Ticket t) {id=destruct t;fail_cleanup(id)}
struct Bad {int code}
noinline attempt(int n) {
    t=Ticket(n)
    if n<0 {return err(Bad(n))}
    close(t)
    return n
}
noinline forward(int n) {return attempt(n)}
print(forward(read_int(stdin)))
"""
        self.source(source)
        result = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(result.stderr, b"panic at line 3: cleanup negative\nsecondary err at line 8: Bad {code=-3}\n")
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")
        self.source("""linear(close,fail=rollback) struct Ticket { int id }
close(Ticket t) {_=destruct t}
rollback(Ticket t) {_=destruct t;panic("cleanup")}
struct Bad {int code}
noinline int panic worker(int n) {if n<0 {panic("child")};return n}
noinline attempt(int n) {
    t=Ticket(n)
    apply(sched=Scheduler(threads=3)) {
        a=spawn worker(n)
        if n<0 {return err(Bad(n))}
        print(await a)
    }
    close(t)
}
attempt(read_int(stdin))
""")
        result = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(result.stderr, b"panic at line 5: child\nsecondary err at line 10: Bad {code=-3}\n"
                         b"additional cleanup failures\n")
        self.assertEqual(self.command("run", stdin=b"9\n").stdout, b"9\n")

    def test_native_owned_nested_failure_reports_only_public_fields(self):
        self.source("""struct Inner { str message; int id }
struct Outer { int code; Inner data; str _private }
noinline worker(int n) { return err(Outer(n,Inner(str(n),n+1),str(n+2))) }
worker(read_int(stdin))
""")
        result = self.command("run", stdin=b"-3\n", status=1)
        self.assertEqual(result.stderr, b"err at line 3: Outer {code=-3, data.message=-3, data.id=-2}\n")
        self.assertEqual(result.stdout, b"")

    def test_dead_failure_destroyer_does_not_change_declared_outcomes(self):
        source = """linear(close,fail=rollback) struct Ticket { int id }
close(Ticket t) { _ = destruct t }
rollback(Ticket t) { _ = destruct t; panic("cleanup") }
struct Bad { int code }
noinline int err(Bad) attempt(int n) {
    t=Ticket(n)
    close(t)
    if n<0 { return err(Bad(n)) }
    return n
}
match attempt(read_int(stdin)) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.code)
}
"""
        self.source(source)
        for value in (b"-3\n", b"9\n"):
            self.assertEqual(self.command("run", stdin=value).stdout, value)
        listing = self.command("build", "--asm", "--no-cache", "-Werror").stdout
        self.assertNotIn(b"<rt_track>", listing)
        self.assertNotIn(b"<rollback>", listing)
        (self.work / "main").unlink()
        self.reject(source.replace("    close(t)\n    if n<0", "    if n<0").replace(
            "    return n\n", "    close(t)\n    return n\n"), "undeclared outcome")

    def test_dead_typed_failure_destroyer_adds_no_unreachable_panic(self):
        self.source("""struct Bad {int code}
linear(close,fail=rollback) struct Ticket {int id}
close(Ticket t) {_=destruct t}
rollback(Ticket t) {id=destruct t;panic(Bad(id))}
noinline int err(Bad) attempt(int n) {
    t=Ticket(n)
    close(t)
    if n<0 {return err(Bad(n))}
    return n
}
match attempt(read_int(stdin)) {ok(v)=>print(v) err(Bad b)=>print(b.code)}
""")
        result = self.command("run", "-Werror", stdin=b"-3\n")
        self.assertEqual(result.stdout, b"-3\n")
        self.assertEqual(result.stderr, b"")

    def test_unhandled_typed_outcomes_report_native_payload_fields(self):
        self.source("""struct BadOffset { int offset; uint8 code }
int err(BadOffset) fail(int n) {
    if n<0 {return err(BadOffset(n,(uint8)7))}
    return n
}
n=read_int(stdin)
print(fail(n))
""")
        for target in ("v1", "v3"):
            failure = self.command("run", "--target="+target, stdin=b"-12\n", status=1)
            self.assertEqual(failure.stderr, b"err at line 3: BadOffset {offset=-12, code=7}\n")
            self.assertEqual(failure.stdout, b"")
            self.assertEqual(self.command("run", "--target="+target, stdin=b"9\n").stdout, b"9\n")
        self.source("""struct Inner { int8 low; double real }
struct Wide { int64 offset; Inner inner; bool flag }
int panic(Wide) fail(int n) {
    if n<0 {return panic(Wide((int64)n,Inner((int8)-3,2.5),true))}
    return n
}
n=read_int(stdin)
print(fail(n))
""")
        for target in ("v1", "v3"):
            failure = self.command("run", "--target="+target, stdin=b"-42\n", status=1)
            self.assertEqual(failure.stderr, b"panic at line 4: Wide {offset=-42, inner.low=-3, inner.real=2.5, flag=true}\n")
            self.assertEqual(self.command("run", "--target="+target, stdin=b"9\n").stdout, b"9\n")

        self.source("""struct Secret { int public; int _hidden }
int err(Secret) fail(int n) { return err(Secret(n,1234)) }
n=read_int(stdin)
print(fail(n))
""")
        failure = self.command("run", stdin=b"5\n", status=1)
        self.assertEqual(failure.stderr, b"err at line 2: Secret {public=5}\n")

    def test_pure_small_outcome_leaf_has_no_runtime_frame(self):
        self.source("""struct BadOffset { int offset }
struct RetryLater { int delay }
noinline int err(BadOffset | RetryLater) choose(int n) {
    if (n & 3)==0 {return err(BadOffset(n))}
    if (n & 3)==1 {return err(RetryLater(n))}
    return n
}
n=read_int(stdin)
print(match choose(n) { ok(x) => x; err(BadOffset e) => e.offset*2; err(RetryLater e) => e.delay*3 })
""")
        for target in ("v1", "v3"):
            for n, expected in ((4, 8), (5, 15), (6, 6)):
                self.assertEqual(self.command("run", "--target="+target, stdin=f"{n}\n".encode()).stdout,
                                 f"{expected}\n".encode())
            asm = body(self.command("build", "--asm", "--no-cache", "--target="+target).stdout.decode(), "choose")
            self.assertNotRegex(asm, r"\b(call|push|pop)\b")
            self.assertNotIn("rt_reserve", asm)
            self.assertNotIn("rt_leave", asm)
            caller = body(self.command("build", "--asm", "--no-cache", "--target="+target).stdout.decode(), "main")
            self.assertNotIn("rt_catch_discard", caller)

    def test_typed_leaf_preserves_scalar_bits_and_builtin_failures(self):
        self.source("""struct BadFloat { float f }
struct BadPair { int8 low; uint16 high }
noinline float err(BadFloat) one(float x, int n) {
    if n<0 {return err(BadFloat(x))}
    return x
}
noinline int err(BadPair) pair(int a, int8 b, uint16 c) {
    if a<0 {return err(BadPair(b,c))}
    return a
}
n=read_int(stdin)
print(match one(-1.25,n) { ok(v) => v; err(BadFloat e) => e.f })
match pair(n,(int8)-7,(uint16)4321) { ok(v) => {print(v)}; err(BadPair e) => {print(e.low,e.high)} }
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"-8\n").stdout,
                             b"-1.25\n-7 4321\n")
            self.assertEqual(self.command("run", "--target="+target, stdin=b"8\n").stdout,
                             b"-1.25\n8\n")
        self.source("""struct BadOffset { int offset }
int err(BadOffset) panic(IntegerOverflow) fail(int n) {
    if n<0 {return err(BadOffset(n))}
    return n+1
}
n=read_int(stdin)
print(fail(n))
""")
        failure = self.command("run", stdin=b"2147483647\n", status=1)
        self.assertIn(b"IntegerOverflow", failure.stderr)
        self.assertEqual(self.command("run", stdin=b"8\n").stdout, b"9\n")

    def test_typed_catches_do_not_discard_legacy_diagnostics(self):
        self.source("""struct BadOffset { int offset }
noinline int err(BadOffset) typed(int n) {
    if n<0 {return err(BadOffset(n))}
    return n
}
legacy(int n) {
    if n<0 {return err("legacy "+str(n))}
    return n
}
n=read_int(stdin)
match legacy(n) { ok(v) => { print(v) }; err(e) => { print(e); print(-1) } }
print(match typed(n) { ok(v) => v; err(BadOffset e) => e.offset })
""")
        self.assertEqual(self.command("run", stdin=b"-12\n").stdout, b"legacy -12\n-1\n-12\n")
        self.assertEqual(self.command("run", stdin=b"8\n").stdout, b"8\n8\n")
        code = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_catch_discard>", code)

    def test_unique_whole_strings_use_no_reference_count_helpers(self):
        self.source("""
n=read_int(stdin)
text=read_line(stdin)
number=str(n)
joined=text+":"+number
joined+=joined
print(joined,joined.len())
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"7\nhi\n").stdout,
                             b"hi:7hi:7 8\n")
            asm=self.command("build","--no-cache","--asm","--target="+target).stdout
            for helper in (b"<rt_unique_input_whole>", b"<rt_unique_format_whole_integer>",
                           b"<rt_unique_join_whole>", b"<rt_unique_extend_self>",
                           b"<rt_move_unique_whole_text>", b"<rt_drop_unique_whole_text>",
                           b"<rt_leave_unique_owned>", b"<acquire_unique>"):
                self.assertIn(helper, asm)
            for helper in (b"<rt_input_whole>", b"<rt_copy_whole_text>", b"<rt_move_whole_text>",
                           b"<rt_drop_whole_text>", b"<rt_leave_owned>", b"<acquire>"):
                self.assertNotIn(helper, asm)

    def test_image_shares_self_and_general_text_extension(self):
        source="""
noinline self_grow(int n) {
    text=str(n)
    text+=text
    return text.len()
}
n=read_int(stdin)
print(self_grow(n))
"""
        self.source(source)
        self.assertEqual(self.command("run",stdin=b"123\n").stdout,b"6\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_extend_self>",listing)
        self.assertNotIn(b"<rt_unique_extend_whole>",listing)
        self.source(source+"""
noinline other_grow(int n) {
    text=str(n)
    text+="!"
    return text.len()
}
print(other_grow(n))
""")
        self.assertEqual(self.command("run",stdin=b"123\n").stdout,b"6\n4\n")
        warm=self.command("build","--asm").stdout
        self.assertIn(b"<rt_unique_extend_whole>",warm)
        self.assertNotIn(b"<rt_unique_extend_self>",warm)
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),binary)

    def test_homogeneous_owned_text_lists_have_native_header_cells(self):
        fixtures = [
            ("""n=read_int(stdin)
list(str) xs=[]
for i in 1..n { xs.append(str(i)) }
print(xs)
print(xs.len())
print(xs.join(","))
""", b"3\n", b"[1, 2, 3]\n3\n1,2,3\n", b"<rt_new_header_list>", b"<rt_push_header_list>"),
            ("""xs=["alpha","beta",""]
print(xs)
print(xs.len())
print(xs.join("|"))
""", b"", b"[alpha, beta, ]\n3\nalpha|beta|\n", b"<rt_new_static_header_list>", b"<rt_push_static_header_list>"),
        ]
        for source, stdin, output, make, push in fixtures:
            self.source(source)
            for target in ("v1", "v3"):
                self.assertEqual(self.command("run", "--target="+target, stdin=stdin).stdout, output)
                asm = self.command("build", "--no-cache", "--asm", "--target="+target).stdout
                for helper in (make, push, b"<rt_print_header_list>", b"<rt_join_unique_header_list>", b"<acquire_unique>"):
                    self.assertIn(helper, asm)
                for helper in (b"<rt_append>", b"<rt_copy>", b"<rt_print_list>", b"<acquire>"):
                    self.assertNotIn(helper, asm)
                cold = (self.work / "main").read_bytes()
                self.command("build", "--target="+target)
                self.assertEqual((self.work / "main").read_bytes(), cold)
                self.command("build", "--target="+target)
                self.assertEqual((self.work / "main").read_bytes(), cold)
                report = self.command("layout", "--target="+target).stdout
                self.assertIn(b"native owner 16 bytes   alignment 8   stride 8", report)
        self.source("""n=read_int(stdin)
xs=["alpha",str(n)]
print(xs,xs.len(),xs.join(","))
""")
        self.assertEqual(self.command("run", stdin=b"3\n").stdout, b"[alpha, 3] 2 alpha,3\n")

    def test_unique_scalar_list_aliases_keep_one_owner(self):
        self.source("""
n=read_int(stdin)
xs=[n,2,3]
ys=xs
zs=ys
print(xs.len(),ys[1],zs.sum(),zs)
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"4\n").stdout,
                             b"3 2 9 [4, 2, 3]\n")
            asm=self.command("build","--no-cache","--asm","--target="+target).stdout
            for helper in (b"<rt_new_unique_packed>", b"<rt_move_unique_packed>",
                           b"<rt_drop_unique_packed>", b"<rt_release_unique_packed_frame>"):
                self.assertIn(helper, asm)
            for helper in (b"<rt_copy_packed>", b"<rt_drop_packed>", b"<rt_move_packed>"):
                self.assertNotIn(helper, asm)
        (self.work / "main").unlink()
        self.reject("""
n=read_int(stdin)
xs=[n,2,3]
ys=xs
xs.append(4)
print(ys,xs)
""", "use of moved value")
        self.output("""
xs=[1,2,3]
ys=copy(xs)
xs.append(4)
print(ys,xs)
""", "[1, 2, 3] [1, 2, 3, 4]\n")

    def test_native_scalar_register_result_for_mixed_kernel_frames(self):
        self.source("""
struct Bag { list(int) xs; list(int) ys }
noinline measure(Bag b) { return b.xs.sum()+b.ys.sum() }
noinline work(int n) { return measure(Bag([n,1],[2,3])) }
print(work(4))
match work(2147483647) { ok(v)=>print(v) panic(e)=>print(e) }
print(work(-8))
""")
        for target in ("v1","v2","v3","v4"):
            self.assertEqual(self.command("run","--target="+target).stdout,b"10\nIntegerOverflow\n-2\n")
            lower=self.command("lower","--target="+target).stdout
            self.assertIn(b"measure, typed argument frame ABI, packed list arguments, register scalar result",lower)
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            body=re.split(rb"(?m)^\w+:\n",asm.split(b"measure:\n",1)[1],maxsplit=1)[0]
            self.assertIn(b"<rt_sum_packed_i32>",body)
            self.assertIn(b"mov rdx, r13",body)
            self.assertNotIn(b"<rt_result>",body)
            binary=(self.work/"main").read_bytes()
            self.command("build","--target="+target)
            self.assertEqual(binary,(self.work/"main").read_bytes())

    def test_affix_predicates_do_not_create_managed_boolean_slots(self):
        self.source("""
struct Bytes { str text; str query }
struct Wide { utf16 text; utf16 query }
noinline bytes(Bytes b) {
    return (1 if b.text.startswith(b.query) else 0)+(2 if b.text.endswith(b.query) else 0)
}
noinline wide(Wide b) {
    return (1 if b.text.startswith(b.query) else 0)+(2 if b.text.endswith(b.query) else 0)
}
print(bytes(Bytes("ababa","ab")),bytes(Bytes("abc","z")),bytes(Bytes("","")))
print(wide(Wide("é😀é","é")),wide(Wide("Ā","ÿ")),wide(Wide("","")))
""")
        for target in ("v1","v2","v3","v4"):
            self.assertEqual(self.command("run","--target="+target).stdout,b"1 0 3\n3 0 3\n")
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            self.assertIn(b"<rt_affix_whole",asm)
            self.assertIn(b"<rt_affix_whole16>",asm)
            for helper in (b"<rt_drop>",b"<rt_copy>",b"<rt_move>"):
                self.assertNotIn(helper,asm)
            binary=(self.work/"main").read_bytes()
            self.command("build","--target="+target)
            self.assertEqual(binary,(self.work/"main").read_bytes())

    def test_scalar_list_aliases_end_before_later_mutations(self):
        self.source("""
let n=read_int(stdin)
mut xs=[n,2,3]
let alias=xs
let other=alias
print(alias[0],other.len(),other.sum())
xs.append(4)
xs[1]=9
xs.append(5)
print(xs)
""")
        for target in ("v1", "v2", "v3", "v4"):
            self.assertEqual(self.command("run","--target="+target,stdin=b"5\n").stdout,
                             b"5 3 10\n[5, 9, 3, 4, 5]\n")
            asm=self.command("build","--no-cache","--asm","--target="+target).stdout
            self.assertIn(b"<rt_new_unique_packed>",asm)
            self.assertIn(b"<rt_drop_unique_packed>",asm)
            for symbol in (b"<rt_copy_packed>",b"<rt_drop_packed>",b"<rt_move_packed>"):
                self.assertNotIn(symbol,asm)
            binary=(self.work/"main").read_bytes()
            self.command("build","--target="+target)
            self.assertEqual(binary,(self.work/"main").read_bytes())
        (self.work / "main").unlink()
        self.reject("""
mut xs=[1,2,3]
let alias=xs
xs.append(4)
print(alias[1])
xs.append(5)
""", "use of moved value")
        self.output("""
mut xs=[1,2,3]
let snapshot=copy(xs)
xs[1]=9
print(snapshot[1])
xs.append(5)
print(xs)
""", "2\n[1, 9, 3, 5]\n")

    def test_compact_split_view_lists(self):
        self.source("""
text=read_line(stdin)
parts=text.split(",")
alias=parts
print(parts.len(),alias[0],parts[-1],alias[1].len())
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target=" + target, stdin=b"a,,b,\n").stdout, b"4 a  0\n")
            asm = self.command("build", "--no-cache", "--asm", "--target=" + target).stdout.decode()
            self.assertIn("<rt_split_unique_view_list_header", asm)
            self.assertNotIn("<rt_get_view_list>", asm)
            self.assertNotIn("<rt_copy_packed>", asm)
            self.assertIn("<rt_release_unique_packed_frame>", asm)
        self.assertIn(b"OutOfBounds", self.command("run", stdin=b"single\n", status=1).stderr)

    def test_native_header_and_borrowed_span_sources(self):
        self.source("""
parts="a,b,c".split(",")
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run").stdout,b"3 a c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.source("""
text=read_line(stdin)
parts=text.split(",")
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin=b"a,b,c\n").stdout,b"3 a c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertTextHelper(b"<rt_input_whole>",asm)
        self.assertIn(b"<rt_split_unique_view_list_header",asm)
        self.source("""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin=b"xa,b,cy\n").stdout,b"3 a c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertIn(b"<rt_unique_input_whole>",asm)
        self.assertNotIn(b"<rt_split_view_list_header",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_drop>",asm)

    def test_literal_span_split_and_lines_keep_static_source_storage(self):
        self.source("""
n=read_int(stdin)
text="xa,b,cy"
view=text[n:-1]
parts=view.split(",")
print(parts.len(),parts[0],parts[-1],parts.join("/"))
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"3 a c a/b/c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_split_view_list_auto>",asm)
        self.assertNotIn(b"<rt_drop>",asm)
        self.source(r"""
n=read_int(stdin)
text=utf16("xA\u{0085}B\u{2028}Cy")
view=text[n:-1]
parts=view.lines()
print(parts.len(),parts[0].len(),parts[-1].len())
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"3 1 1\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_lines_unique_view_list_span16>",asm)
        self.assertIn(b"<rt_view_text_span16>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.source(r"""
n=read_int(stdin)
text=utf16("xA\u{0085}B\u{2028}Cy")
view=text[n:-1]
parts=view.lines()
print(parts.len(),utf8(parts[0]),utf8(parts[-1]))
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"3 A C\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_lines_unique_view_list_span16>",asm)
        self.assertIn(b"<rt_unique_transcode_native>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_lines_view_list16>",asm)
        # Static and owned definitions take separately verified native
        # continuations; the literal branch never becomes a heap owner.
        self.source("""
tainted str text="xa,b,cy"
if read_int(stdin)>0 { text=read_line(stdin) }
n=read_int(stdin)
view=text[n:-1]
parts=view.split(",")
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin=b"1\nxp,q,ry\n1\n").stdout,b"3 p r\n")
        self.assertEqual(self.command("run",stdin=b"0\n1\n").stdout,b"3 a c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertNotIn(b"<rt_split_view_list_span_borrowed",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_drop_view_list>",asm)
        self.assertNotIn(b"<rt_copy_whole_text>",asm)

    def test_mixed_static_and_owned_wide_piece_continuations(self):
        self.source(r"""
noinline run() {
    tainted utf16 text=utf16("x😀\u{0085}by")
    if read_int(stdin)>0 {text=utf16(read_line(stdin))}
    n=read_int(stdin)
    view=text[n:-1]
    parts=view.lines()
    print(parts.len(),parts[0],parts[-1],view.len())
    return 1
}
match run() {ok(v)=>print(v);err(e)=>print(e)}
match run() {ok(v)=>print(v);err(e)=>print(e)}
match run() {ok(v)=>print(v);err(e)=>print(e)}
""")
        data="0\n1\n1\nxA\u0085By\n1\n0\n2\n".encode()
        expected="2 😀 b 4\n1\n2 A B 3\n1\nInvalidEncoding\n".encode()
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=data).stdout,expected)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_lines_unique_view_list_span16>",b"<rt_view_text_span16>",b"<rt_drop_unique_whole_text>"):
                self.assertIn(helper,listing)
            for helper in (b"<rt_get_view_list>",b"<rt_drop_view_list>",b"<rt_copy_whole_text>",b"<rt_drop_whole_text>"):
                self.assertNotIn(helper,listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline run(bool dynamic) heap(0) {
    mut tainted str text="abcd"
    if dynamic {text=read_line(stdin)}
    let view=text[1:]
    return view.len()
}
match run(false) {ok(v)=>print(v);err(e)=>print(e)}
match run(true) {ok(v)=>print(v);err(e)=>print(e)}
""")
        self.assertEqual(self.command("run",stdin=b"hello\n").stdout,b"3\nOutOfMemory\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span>",listing)
        self.assertIn(b"<rt_unique_input_whole>",listing)
        self.assertNotIn(b"<rt_copy_whole_text>",listing)
        (self.work/"main").unlink(missing_ok=True)
        self.reject("""
tainted str text="abc"
if read_int(stdin)>0 {text=read_line(stdin)}
view=text[1:]
text=read_line(stdin)
print(view)
""","cannot be used after its source")

    def test_nested_dynamic_spans_keep_source_live_and_bound_delimiters(self):
        for encoding, conversion, delimiter, width, total in (
            ("str","read_line(stdin)",'"ab"',4,8),
            ("utf8","utf8(read_line(stdin))",'"ab"',4,8),
            ("utf16","utf16(read_line(stdin))",'utf16("ab")',2,6),
        ):
            with self.subTest(encoding=encoding):
                self.source(f"""
text={conversion}
first=text[1:-1]
view=first[:-1]
parts=view.split({delimiter})
last=parts[-1]
print(parts.len(),parts[0],parts[0].len(),view.len())
print(last,parts.join({delimiter}))
""")
                self.assertEqual(self.command("run",stdin="x😀abMabz\n".encode()).stdout,
                                 f"2 😀 {width} {total}\nMa 😀abMa\n".encode())
                # The final "b" completing the trailing delimiter lies
                # just outside the selected span in the same allocation.
                asm=self.command("build","--no-cache","--asm").stdout
                self.assertIn(b"<rt_split_unique_view_list_span",asm)
                self.assertIn(b"<rt_unique_input_whole>",asm)
                self.assertNotIn(b"<rt_get_view_list>",asm)
                self.assertNotIn(b"<rt_drop>",asm)
                self.assertNotIn(b"<rt_drop_slice>",asm)
                if encoding == "utf8":
                    self.assertIn(b"<rt_move_unique_whole_text>",asm)
                    self.assertNotIn(b"<rt_copy_whole_text>",asm)
                    self.assertNotIn(b"<rt_drop_whole_text>",asm)
        for encoding, total in (("str",9),("utf16",7)):
            with self.subTest(lines=encoding):
                self.source(f"""
text={encoding}(read_line(stdin)+"\\r\\nB\\r\\nTail")
first=text[1:-4]
view=first[:-1]
parts=view.lines()
print(parts.len(),parts[0],parts[-1],view.len())
""")
                self.assertEqual(self.command("run",stdin="x😀A\n".encode()).stdout,
                                 f"2 😀A B {total}\n".encode())
                asm=self.command("build","--no-cache","--asm").stdout
                self.assertIn(b"<rt_lines_unique_view_list_span",asm)
                self.assertNotIn(b"<rt_get_view_list>",asm)
                self.assertNotIn(b"<rt_drop_slice>",asm)
        self.source("""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
last=parts[-1]
text=read_line(stdin)
print(last)
""")
        self.assertIn(b"cannot be used after its source",self.command("check",status=1).stderr)

    def test_piece_transforms_produce_independent_native_owners(self):
        self.source("""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
saved=copy(parts[0])
rev=parts[-1].reversed()
up=parts[1].upper()
text=read_line(stdin)
print(saved,rev,up,text)
""")
        self.assertEqual(self.command("run",stdin=b"xa,b,cy\nother\n").stdout,b"a c B other\n")
        asm=self.command("build","--no-cache","--asm").stdout
        for symbol in (b"<rt_unique_clone_native_text>",b"<rt_unique_reverse_native_byte>",
                       b"<rt_unique_case_native_byte>",b"<rt_split_unique_view_list_span"):
            self.assertIn(symbol,asm)
        for symbol in (b"<rt_get_view_list>",b"<rt_clone>",b"<rt_case>",b"<rt_reversed>",b"<rt_drop>"):
            self.assertNotIn(symbol,asm)

    def test_explicit_piece_copy_can_be_edited_without_runtime_sharing(self):
        self.source("""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
owned=copy(parts[0])
owned[0]=90
print(owned,parts[0])
""")
        self.assertEqual(self.command("run",stdin=b"xabc,defy\n").stdout,b"Zbc abc\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_clone_native_text>",asm)
        self.assertIn(b"<rt_set_unique_whole_text>",asm)
        self.assertNotIn(b"<rt_set_whole_text>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.source("""
text=utf16(read_line(stdin))
view=text[1:-1]
parts=view.split(utf16(","))
owned=copy(parts[0])
owned[0]=90
print(owned,parts[0])
""")
        self.assertEqual(self.command("run",stdin="xabc,defy\n".encode()).stdout,b"Zbc abc\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_clone_native_text16>",asm)
        self.assertIn(b"<rt_set_unique_whole_text16>",asm)
        self.assertNotIn(b"<rt_set_whole_text16>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)

    def test_static_view_result_uses_pointer_and_length_across_calls(self):
        self.source("""
noinline suffix(int n) { return "abcdef"[n:] }
noinline forward(int n) { return suffix(n) }
noinline choose(int n,bool b) { if b {return "abc"[n:]}; return "uvwxyz"[n:] }
n=read_int(stdin)
first=forward(n)
second=suffix(n+1)
print(first,second,choose(n,true),choose(n,false))
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"bcdef cdef bc vwxyz\n")
        self.assertEqual(self.command("run",stdin=b"6\n").stdout,b"   \n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span>",asm)
        for symbol in (b"<rt_result>",b"<rt_move_slice>",b"<rt_drop_slice>",b"<rt_view_words>",b"<rt_drop>"):
            self.assertNotIn(symbol,asm)
        self.source("""
noinline wide(int n) { return utf16("x😀zy")[n:-1] }
view=wide(read_int(stdin))
print(view,view.len())
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,"😀z 3\n".encode())
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span16>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)
        self.source("""
noinline suffix(int n) { return "abcdef"[n:] }
view=suffix(read_int(stdin))
owned=copy(view)
owned[0]=90
print(view,owned)
""")
        self.assertEqual(self.command("run",stdin=b"2\n").stdout,b"cdef Zdef\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_clone_native_text>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop>",asm)

    def test_caller_owned_view_results_have_static_loans(self):
        self.source("""
noinline suffix(tainted str text,int n) { return text[n:] }
noinline forward(tainted str text,int n) { return suffix(text,n) }
text=read_line(stdin)
a=forward(text,1)
b=suffix(text,2)
print(a,b,text)
""")
        self.assertEqual(self.command("run",stdin=b"abcdef\n").stdout,b"bcdef cdef abcdef\n")
        asm=self.command("build","--no-cache","--asm").stdout
        for symbol in (b"<rt_unique_input_whole>",b"<rt_view_text_span>",b"<rt_drop_unique_whole_text>"):
            self.assertIn(symbol,asm)
        for symbol in (b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_result>",b"<rt_move_slice>",b"<rt_drop_slice>",b"<rt_drop>"):
            self.assertNotIn(symbol,asm)
        self.source("""
noinline suffix(tainted str_view text,int n) {return text[n:]}
text=read_line(stdin)
window=text[1:-1]
view=suffix(window,1)
print(view,view.len(),window)
""")
        self.assertEqual(self.command("run",stdin=b"xabcdefy\n").stdout,b"bcdef 5 abcdef\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)
        self.source("""
noinline suffix(tainted utf16 text,int n) {return text[n:]}
text=utf16(read_line(stdin))
view=suffix(text,1)
print(view,view.len())
""")
        self.assertEqual(self.command("run",stdin="x🙂z\n".encode()).stdout,"🙂z 3\n".encode())
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span16>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)
        for change in ('text=read_line(stdin)','text[1]=90'):
            self.source("""
noinline suffix(tainted str text,int n){return text[n:]}
text=read_line(stdin)
view=suffix(text,1)
CHANGE
print(view)
""".replace("CHANGE",change))
            self.assertIn(b"cannot be used after its source",self.command("check",status=1).stderr)

    def test_post_flow_span_selection_checks_actual_owner_destruction(self):
        self.source("""
noinline suffix(tainted str text,int n) {return text[n:]}
text=read_line(stdin)
view=suffix(text,1)
items=[1,2]
items.append(3)
print(view,items)
""")
        self.assertEqual(self.command("run",stdin=b"abc\n").stdout,b"bc [1, 2, 3]\n")
        # The unsupported local loan region must remain executable after
        # rechecking the ABI against the actual inserted DROP operations.
        self.command("build","--no-cache")

    def test_borrowed_result_packets_end_inside_each_iteration(self):
        self.source("""
noinline suffix(tainted str text,int n) {return text[n:]}
n=read_int(stdin)
text=read_line(stdin)
tainted int total=0
for i in 1..n {view=suffix(text,i&1); total+=view.len()+view[0]}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\nabcdef\n").stdout,b"309\n")
        self.assertEqual(self.command("run",stdin=b"0\nabcdef\n").stdout,b"0\n")
        self.assertIn(b"OutOfBounds",self.command("run",stdin=b"1\na\n",status=1).stderr)
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_input_whole>",asm)
        self.assertIn(b"<rt_view_text_span>",asm)
        for symbol in (b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_result>",b"<rt_drop_slice>"):
            self.assertNotIn(symbol,asm)
        self.source("""
noinline suffix(tainted str text,int n) {return text[n:]}
n=read_int(stdin)
tainted int total=0
for i in 1..n {text=read_line(stdin); view=suffix(text,1); total+=view.len()+view[0]}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"2\nabcdef\nxyz\n").stdout,b"226\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop_whole_text>",asm)

    def test_result_view_may_borrow_from_multiple_caller_owners(self):
        self.source("""
noinline choose(tainted str a,tainted str b,tainted bool left) {
    if left {return a[1:]}; return b[1:]
}
noinline forward(tainted str a,tainted str b,tainted bool left) {return choose(a,b,left)}
n=read_int(stdin)
a=read_line(stdin)
b=read_line(stdin)
v=forward(a,b,n>0)
print(v,v.len(),a,b)
""")
        self.assertEqual(self.command("run",stdin=b"1\nxabc\nydef\n").stdout,b"abc 3 xabc ydef\n")
        self.assertEqual(self.command("run",stdin=b"0\nxabc\nydef\n").stdout,b"def 3 xabc ydef\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_input_whole>",asm)
        self.assertIn(b"<rt_view_text_span>",asm)
        for symbol in (b"<rt_result>",b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_drop_slice>"):
            self.assertNotIn(symbol,asm)
        self.source("""
noinline choose(tainted str a,tainted str b,tainted bool left) {
    if left {return a[1:]}; return b[1:]
}
n=read_int(stdin)
a=read_line(stdin)
v=choose(a,"xstatic",n>0)
print(v,v.len(),a)
""")
        self.assertEqual(self.command("run",stdin=b"0\nxabc\n").stdout,b"static 6 xabc\n")
        self.assertEqual(self.command("run",stdin=b"1\nxabc\n").stdout,b"abc 3 xabc\n")
        self.assertNotIn(b"<rt_result>",self.command("build","--no-cache","--asm").stdout)
        self.source("""
noinline choose(tainted str a,tainted str b,tainted bool left) {if left {return a[1:]}; return b[1:]}
n=read_int(stdin)
a=read_line(stdin)
b=read_line(stdin)
tainted int total=0
for i in 1..n {v=choose(a,b,(i&1)==0);total+=v.len()+v[0]}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\nxabc\nydef\n").stdout,b"306\n")
        self.assertEqual(self.command("run",stdin=b"0\nxabc\nydef\n").stdout,b"0\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_copy_whole_text>",asm)
        for owner in ('a','b'):
            self.source("""
noinline choose(tainted str a,tainted str b,tainted bool left) {if left {return a[1:]}; return b[1:]}
n=read_int(stdin)
a=read_line(stdin)
b=read_line(stdin)
v=choose(a,b,n>0)
OWNER=read_line(stdin)
print(v)
""".replace("OWNER",owner))
            self.assertIn(b"cannot be used after its source",self.command("check",status=1).stderr)

    def test_view_identity_and_literal_result_use_span_representation(self):
        self.source("""
noinline identity(tainted str_view x) {return x}
noinline str_view literal() {return "abc"}
text=read_line(stdin)
view=identity(text[1:-1])
print(view,view.len(),text,literal(),literal().len())
""")
        self.assertEqual(self.command("run",stdin=b"xab cdy\n").stdout,b"ab cd 5 xab cdy abc 3\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_print_text_span>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)

    def test_borrowed_result_spans_feed_piece_lists_and_explicit_copies(self):
        self.source("""
noinline suffix(tainted str text,int n) {return text[n:]}
text=read_line(stdin)
parts=suffix(text,1).split(",")
owned=copy(parts[0])
owned[0]=90
print(owned,parts[0],text)
""")
        self.assertEqual(self.command("run",stdin=b"xabc,def\n").stdout,b"Zbc abc xabc,def\n")
        asm=self.command("build","--no-cache","--asm").stdout
        for symbol in (b"<rt_unique_input_whole>",b"<rt_split_unique_view_list_span",b"<rt_view_text_span>",
                       b"<rt_unique_clone_native_text>",b"<rt_set_unique_whole_text>"):
            self.assertIn(symbol,asm)
        for symbol in (b"<rt_get_view_list>",b"<rt_result>",b"<rt_drop_whole_text>",b"<rt_copy_whole_text>",b"<rt_drop>"):
            self.assertNotIn(symbol,asm)
        self.source("""
noinline suffix(tainted str text,int n) {return text[n:]}
text=read_line(stdin)
parts=suffix(text,1).split(",")
print(parts.join("/"),text)
""")
        self.assertEqual(self.command("run",stdin=b"xabc,def\n").stdout,b"abc/def xabc,def\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.assertNotIn(b"<rt_drop_whole_text>",asm)
        self.source("""
noinline suffix(tainted utf16 text,int n) {return text[n:]}
text=utf16(read_line(stdin))
parts=suffix(text,1).lines()
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin="xA\u0085B\u2028C\n".encode()).stdout,b"3 A C\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_lines_unique_view_list_span16>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.source("""
noinline suffix(tainted str text,int n) {return text[n:]}
n=read_int(stdin)
text=read_line(stdin)
tainted int total=0
for i in 1..n {parts=suffix(text,1).split(",");total+=parts.len()+parts[0].len()+parts[-1].len()}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\nxabc,def\n").stdout,b"24\n")
        self.assertEqual(self.command("run",stdin=b"0\nxabc,def\n").stdout,b"0\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertIn(b"<rt_unique_input_whole>",asm)
        self.assertNotIn(b"<rt_copy_whole_text>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_result>",asm)

    def test_static_return_spans_feed_compact_piece_lists(self):
        self.source("""
noinline body(int n) { return "xa,b,cy"[n:-1] }
noinline forward(int n) { return body(n) }
parts=forward(read_int(stdin)).split(",")
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"3 a c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.source("""
noinline body(int n) { return utf16("xA\\u{0085}B\\u{2028}Cy")[n:-1] }
parts=body(read_int(stdin)).lines()
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"3 A C\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_lines_unique_view_list_span16>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_result>",asm)
        self.source("""
noinline body(int n) { return "xa,b,cy"[n:-1] }
noinline collect(int n) { return body(n).split(",") }
print(collect(read_int(stdin)))
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"[a, b, c]\n")

    def test_cfg_local_text_loan_uses_static_owner_liveness(self):
        self.source("""
n=read_int(stdin)
text=read_line(stdin)
view=text[1:-1]
tainted int total=0
for i in 1..n { total+=view.len()+view[0] }
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\nxabcy\n").stdout,b"300\n")
        self.assertEqual(self.command("run",stdin=b"0\nxabcy\n").stdout,b"0\n")
        self.assertIn(b"OutOfBounds",self.command("run",stdin=b"1\nxy\n",status=1).stderr)
        asm=self.command("build","--no-cache","--asm").stdout
        for symbol in (b"<rt_unique_input_whole>",b"<rt_view_text_span>",b"<rt_drop_unique_whole_text>"):
            self.assertIn(symbol,asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)
        self.assertNotIn(b"<rt_move_slice>",asm)
        self.source("""
n=read_int(stdin)
text=read_line(stdin)
view=text[1:-1]
if n>0 { print(view[0]) } else { print(view[-1]) }
""")
        self.assertEqual(self.command("run",stdin=b"1\nxabcy\n").stdout,b"97\n")
        self.assertEqual(self.command("run",stdin=b"0\nxabcy\n").stdout,b"99\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_view_text_span>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)
        self.source("""
n=read_int(stdin)
text=read_line(stdin)
tainted int total=0
for i in 1..n {
    view=text[1:-1]
    parts=view.split(",")
    total+=parts.len()+parts[0].len()+parts[-1].len()
}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\nxa,b,cy\n").stdout,b"15\n")
        self.assertEqual(self.command("run",stdin=b"0\nxa,b,cy\n").stdout,b"0\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertNotIn(b"<rt_copy_packed>",asm)
        # A source redefined on each loop iteration is not a stable
        # entry-block generation. Do not apply the entry-owner proof.
        self.source("""
n=read_int(stdin)
tainted int total=0
for i in 1..n {
    text=read_line(stdin)
    view=text[1:-1]
    total+=view.len()+view[0]
}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"2\nxabcy\nxdefy\n").stdout,b"203\n")
        self.assertEqual(self.command("run",stdin=b"0\n").stdout,b"0\n")

    def test_whole_piece_sources_remain_live_without_runtime_sharing(self):
        self.source("""
text=read_line(stdin)
parts=text.split(",")
owned=copy(parts[0])
owned[0]=90
print(owned,parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin=b"abc,def\n").stdout,b"Zbc abc def\n")
        self.assertIn(b"OutOfBounds",self.command("run",stdin=b",def\n",status=1).stderr)
        asm=self.command("build","--no-cache","--asm").stdout
        for symbol in (b"<rt_unique_input_whole>",b"<rt_split_unique_view_list_header",b"<rt_unique_clone_native_text>",b"<rt_set_unique_whole_text>"):
            self.assertIn(symbol,asm)
        for symbol in (b"<rt_get_view_list>",b"<rt_drop_whole_text>",b"<rt_split_view_list_header_owned>"):
            self.assertNotIn(symbol,asm)
        self.source("""
text=utf16(read_line(stdin))
parts=text.split(utf16(","))
owned=copy(parts[0])
owned[0]=90
print(owned,parts[0],parts[-1])
""")
        self.assertEqual(self.command("run",stdin="abc,🙂\n".encode()).stdout,"Zbc abc 🙂\n".encode())
        asm=self.command("build","--no-cache","--asm").stdout
        for symbol in (b"<rt_split_unique_view_list_header16>",b"<rt_unique_clone_native_text16>",b"<rt_set_unique_whole_text16>"):
            self.assertIn(symbol,asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.source("""
n=read_int(stdin)
text=read_line(stdin)
parts=text.split(",")
tainted int total=0
for i in 1..n {
    joined=parts.join("/")
    total+=joined.len()
}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\na,b,c\n").stdout,b"15\n")
        self.assertEqual(self.command("run",stdin=b"0\na,b,c\n").stdout,b"0\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header",asm)
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header>",asm)
        self.assertNotIn(b"<rt_drop_whole_text>",asm)
        self.source("""
text=read_line(stdin)
parts=text.split(",")
last=parts[-1]
text=read_line(stdin)
print(last)
""")
        self.assertIn(b"cannot be used after its source",self.command("check",status=1).stderr)

    def test_text_transform_result_layout_does_not_require_a_native_source(self):
        self.source("""
dataclass A { str text }
a=A("abcd")
t=copy(a.text)
print(t,t.len())
""")
        self.assertEqual(self.command("run").stdout,b"abcd 4\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_clone_native_text>",asm)
        self.assertNotIn(b"<rt_clone>",asm)
        # A generic aggregate result imposes the opposite dependency:
        # its source must remain representable by the generic kernel.
        self.source("""
dataclass A { tainted str text }
origin=read_line(stdin)
upper=origin.upper()
lower=upper.lower()
a=A(lower)
print(a.text)
""")
        self.assertEqual(self.command("run",stdin=b"AbCd\n").stdout,b"abcd\n")
        self.source("""
dataclass A {str name; int n}
noinline measure(A a, tainted str text) {
    val=copy(text)
    print(a.name,val)
    return a.n+val.len()
}
text=read_line(stdin)
print(measure(A("kind",7),text))
""")
        self.assertEqual(self.command("run",stdin=b"abcd\n").stdout,b"kind abcd\n11\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_clone_native_text>",asm)
        self.assertNotIn(b"<rt_clone>",asm)

    def test_piece_source_owner_extends_through_closed_loop(self):
        self.source("""
n=read_int(stdin)
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
tainted int total=0
for i in 1..n {
    joined=parts.join("/")
    total+=joined.len()
}
print(total)
""")
        self.assertEqual(self.command("run",stdin=b"3\nxa,b,cy\n").stdout,b"15\n")
        self.assertEqual(self.command("run",stdin=b"0\nxa,b,cy\n").stdout,b"0\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_span",asm)
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header>",asm)
        self.assertIn(b"<rt_unique_input_whole>",asm)
        self.assertNotIn(b"<rt_drop>",asm)
        self.assertNotIn(b"<rt_drop_slice>",asm)
        self.assertNotIn(b"<rt_drop_whole_text>",asm)

    def test_validation_moves_only_after_successful_check(self):
        self.source("""
noinline read_valid() {return utf8(read_line(stdin))}
match read_valid() {ok(v)=>print(v) err(e)=>print(e) none=>print("none")}
match read_valid() {ok(v)=>print(v) err(e)=>print(e) none=>print("none")}
""")
        self.assertEqual(self.command("run",stdin=b"\xff\nhello\n").stdout,b"InvalidEncoding\nhello\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_unique_input_whole>",asm)
        self.assertIn(b"<rt_validate_span",asm)
        self.assertIn(b"<rt_move_unique_whole_text>",asm)
        self.assertNotIn(b"<rt_copy_whole_text>",asm)

    def test_native_split_separator_and_limit_packets(self):
        self.source("""
text=read_line(stdin)
separator=read_line(stdin)
for limit in [0,1,2,-1] {
    parts=text.split(separator,limit)
    print(parts.len(),parts[-1])
}
""")
        self.assertEqual(self.command("run",stdin=b"a::b::c\n::\n").stdout,b"1 a::b::c\n2 b::c\n3 c\n3 c\n")
        self.source("""
text=utf16(read_line(stdin))
separator=utf16(read_line(stdin))
parts=text.split(separator,1)
print(parts.len(),utf8(parts[0]),utf8(parts[-1]))
""")
        self.assertEqual(self.command("run",stdin=b"a::b::c\n::\n").stdout,b"2 a b::c\n")
        self.assertIn(b"<rt_split_unique_view_list_header16>",self.command("build","--no-cache","--asm").stdout)

    def test_compact_unicode_line_view_lists(self):
        self.source("""
text=utf8(read_line(stdin))
parts=text.lines()
print(parts.len(),parts[0],parts[-1])
""")
        self.assertEqual(self.command("run", stdin="abc\u2028def\n".encode()).stdout, b"2 abc def\n")
        self.assertIn(b"<rt_lines_unique_view_list_header8>", self.command("build", "--no-cache", "--asm").stdout)
        self.source("""
text=utf16(read_line(stdin))
parts=text.lines()
print(parts.len(),utf8(parts[0]),utf8(parts[-1]))
""")
        self.assertEqual(self.command("run", stdin="abc\u0085def\n".encode()).stdout, b"2 abc def\n")
        self.assertIn(b"<rt_lines_unique_view_list_header16>", self.command("build", "--no-cache", "--asm").stdout)

    def test_native_piece_lists_from_borrowed_text_parameters(self):
        self.source("""
noinline inspect(tainted str text) {
    p=text.split(",")
    print(p.len(),p[0],p[-1],p.join("|"))
}
noinline wide(tainted utf16 text) {
    p=text[1:].lines()
    print(p.len(),p[0],p[-1],p.join(utf16("|")))
}
run() {
    text=read_line(stdin)
    inspect(text)
    inspect(text[1:])
    wide(utf16(text))
    text[0]=(uint8)90
    print(text)
}
run()
""")
        expected=b"2 xabc def xabc|def\n2 abc def abc|def\n1 abc,def abc,def abc,def\nZabc,def\n"
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags,stdin=b"xabc,def\n").stdout,expected)
            report=self.command("lower",*flags).stdout
            self.assertIn(b"noinline inspect, typed argument frame ABI, 16-byte borrowed text span",report)
            self.assertIn(b"noinline wide, typed argument frame ABI",report)
            listing=self.command("build","--no-cache","--asm",*flags).stdout
            for helper in (b"rt_split_unique_view_list_span",b"rt_lines_unique_view_list_span16",
                           b"rt_join_unique_borrowed_view_list_header",b"rt_join_unique_borrowed_view_list_header16"):
                self.assertIn(b"<"+helper,listing)
            for helper in (b"rt_get_view_list",b"rt_move_view_list",b"rt_copy_view_list",b"rt_drop_view_list"):
                self.assertNotIn(b"<"+helper+b">",listing)
        self.source("""
noinline show(tainted str text) {print(text)}
noinline inspect(tainted str text) {
    p=text.split(",")
    show(p[0])
}
s=read_line(stdin)
inspect(s)
print(s)
""")
        self.assertEqual(self.command("run",stdin=b"abc,def\n").stdout,b"abc\nabc,def\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline inspect, typed argument frame ABI",report)
        self.assertIn(b"noinline show, typed argument frame ABI, 16-byte borrowed text span",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_split_unique_view_list_header",listing)
        for helper in (b"<rt_get_view_list>",b"<rt_copy_view_list>",b"<rt_drop_view_list>",b"<rt_get_view_span>"):
            self.assertNotIn(helper,listing)

    def test_piece_spans_are_read_only_call_arguments_across_failures(self):
        self.source("""
noinline measure(tainted str x,int offset) { return x.len()+(int)x[offset] }
noinline wide_measure(tainted utf16 x,int offset) { return x.len()+(int)x[offset] }
noinline lookup(tainted str text,int index,int offset) {
    parts=text.split(",")
    return measure(parts[index],offset)
}
noinline wide_lookup(tainted str text,int index,int offset) {
    wide=utf16(text)
    parts=wide.split(utf16(","))
    return wide_measure(parts[index],offset)
}
text=read_line(stdin)
match lookup(text,8,0) {ok(v)=>print(v);panic(p)=>print(p)}
match lookup(text,0,99) {ok(v)=>print(v);panic(p)=>print(p)}
print(lookup(text,0,1),wide_lookup(text,1,0),measure(text,0),text)
""")
        for profile in ("v1","v3"):
            flags=("--target="+profile,)
            self.assertEqual(self.command("run",*flags,stdin=b"abc,def\n").stdout,
                             b"OutOfBounds\nOutOfBounds\n101 103 104 abc,def\n")
            report=self.command("lower",*flags).stdout
            self.assertIn(b"noinline measure, typed argument frame ABI, 16-byte borrowed text span",report)
            self.assertIn(b"noinline wide_measure, typed argument frame ABI, 16-byte borrowed text span",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_split_unique_view_list_header",b"<rt_split_unique_view_list_header16>"):
                self.assertIn(helper,listing)
            for helper in (b"<rt_get_view_list>",b"<rt_copy_view_list>",b"<rt_drop_view_list>",b"<rt_get_view_span>"):
                self.assertNotIn(helper,listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_returned_piece_span_read_preserves_all_caller_origins(self):
        self.source("""
noinline choose(tainted str a,tainted str b,bool left) {
    if left {return a.split(",")}
    return b.split(",")
}
noinline measure(tainted str text,int n) {return text.len()+(int)text[n]}
noinline read(tainted str a,tainted str b,bool left,int offset) {
    p=choose(a,b,left)
    return measure(p[0],offset)+p[1].len()
}
a=read_line(stdin)
b=read_line(stdin)
match read(a,b,true,99) {ok(v)=>print(v);panic(p)=>print(p)}
print(read(a,b,true,0),read(a,b,false,0),a,b)
""")
        for profile in ("v1","v3"):
            flags=("--target="+profile,)
            self.assertEqual(self.command("run",*flags,stdin=b"abc,xy\ndef,z\n").stdout,
                             b"OutOfBounds\n102 104 abc,xy def,z\n")
            report=self.command("lower",*flags).stdout
            self.assertIn(b"noinline choose, typed argument frame ABI, unique caller-borrowed text piece result",report)
            self.assertIn(b"noinline measure, typed argument frame ABI, 16-byte borrowed text span",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_split_unique_view_list_header",listing)
            for helper in (b"<rt_get_view_list>",b"<rt_get_view_span>",b"<rt_copy_view_list>",b"<rt_drop_view_list>",b"<rt_copy_whole_text>"):
                self.assertNotIn(helper,listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline parts(tainted utf16 t) {return t.lines()}
noinline measure(tainted utf16 t) {return t.len()}
run() {
    t=utf16(read_line(stdin))
    p=parts(t)
    print(measure(p[0]),measure(parts(t)[1]),t.len())
}
run()
""")
        self.assertEqual(self.command("run",stdin="😀\u0085x\n".encode()).stdout,b"2 1 4\n")
        report=self.command("lower").stdout
        self.assertIn(b"noinline parts, typed argument frame ABI, unique caller-borrowed text piece result",report)
        self.assertIn(b"noinline measure, typed argument frame ABI, 16-byte borrowed text span",report)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_lines_unique_view_list_header16>",listing)
        self.assertNotIn(b"<rt_get_view_list>",listing)
        self.assertNotIn(b"<rt_drop_view_list>",listing)

    def test_two_returned_piece_lists_share_one_static_owner(self):
        for kind, init, method, data in (
            ("str", "read_line(stdin)", 'split(",")', b"abc,def\n"),
            ("utf16", "utf16(read_line(stdin))", "lines()", "😀\u0085def\n".encode()),
        ):
            self.source(f"""
noinline parts(tainted {kind} text) {{return text.{method}}}
noinline measure(tainted {kind} text,int n) {{return text.len()+(int)text[n]}}
noinline run(int n) {{
    t={init}
    p=parts(t)
    q=parts(t)
    return measure(p[0],n)+measure(q[1],0)
}}
match run(99) {{ok(v)=>print(v);panic(p)=>print(p)}}
print(run(0))
""")
            expected = 3 + 97 + 3 + 100 if kind == "str" else 2 + 0xd83d + 3 + 100
            for profile in ("v1","v3"):
                flags=("--target="+profile,)
                self.assertEqual(self.command("run",*flags,stdin=data+data).stdout,
                                 f"OutOfBounds\n{expected}\n".encode())
                report=self.command("lower",*flags).stdout
                self.assertIn(b"unique caller-borrowed text piece result",report)
                listing=self.command("build","--asm","--no-cache",*flags).stdout
                for helper in (b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_move_whole_text>",
                               b"<rt_copy_view_list>",b"<rt_drop_view_list>"):
                    self.assertNotIn(helper,listing)
                cold=(self.work/"main").read_bytes()
                self.command("build",*flags)
                self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_compact_view_list_loop_and_failure_cleanup(self):
        self.source("""
noinline measure(tainted str text, int n) {
    parts=text.split(",")
    tainted int total=0
    for part in parts { total+=part.len() }
    return total+parts[n].len()
}
text=read_line(stdin)
match measure(text,3) { ok(n)=>print(n) panic(e)=>print(e) }
match measure(text,0) { ok(n)=>print(n) panic(e)=>print(e) }
""")
        result = self.command("run", stdin=b"abc,d\n")
        self.assertEqual(result.stdout, b"OutOfBounds\n7\n")
        asm = self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header", asm)
        self.assertIn(b"<rt_release_unique_packed_frame>", asm)
        self.assertNotIn(b"<rt_get_view_list>", asm)
        self.assertNotIn(b"<rt_leave_view_lists", asm)
        self.assertIn(b"noinline measure, typed argument frame ABI",self.command("lower").stdout)

    def test_borrowed_view_list_iteration_has_no_value_element(self):
        self.source("""
source=read_line(stdin)
parts=source.split(",")
int total=0
for part in parts { total+=int.parse(part) }
print(total)
""")
        self.assertEqual(self.command("run", stdin=b"12,34,56\n").stdout, b"102\n")
        asm=self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header", asm)
        self.assertNotIn(b"<rt_get_view_span>", asm)
        self.assertNotIn(b"<rt_get_view_list>", asm)

    def test_reverse_iterator_borrows_native_text_view_cells(self):
        self.source("""
text=read_line(stdin)
parts=text.split(",")
for part in parts.reverse_iter() { print(part) }
""")
        self.assertEqual(self.command("run",stdin=b"a,b,c\n").stdout,b"c\nb\na\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_get_view_span>",asm)

    def test_direct_view_span_bounds_preserve_recovery(self):
        self.source("""
noinline lookup(tainted str text, int i) {
    parts=text.split(",")
    print(parts[i])
    return parts.len()
}
text=read_line(stdin)
match lookup(text,4) {ok(n)=>print(n) panic(e)=>print(e)}
match lookup(text,1) {ok(n)=>print(n) panic(e)=>print(e)}
""")
        self.assertEqual(self.command("run", stdin=b"a,b,c\n").stdout, b"OutOfBounds\nb\n3\n")
        asm=self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header", asm)
        self.assertIn(b"<rt_release_unique_packed_frame>", asm)
        self.assertIn(b"noinline lookup, typed argument frame ABI",self.command("lower").stdout)
        self.assertNotIn(b"<rt_get_view_span>", asm)
        self.assertNotIn(b"<rt_get_view_list>", asm)

    def test_independent_piece_transform_results_use_native_owners(self):
        self.source("""
noinline part(int n,int index) {
    source=str(n)+",abc"
    parts=source.split(",")
    return copy(parts[index])
}
noinline wide(int n,int index) {
    source=utf16(str(n)+",𐐨")
    parts=source.split(utf16(","))
    return copy(parts[index])
}
noinline upper(int n) {
    source=str(n)+",abc"
    parts=source.split(",")
    return parts[-1].upper()
}
match part(123,9) {ok(v)=>print(v);panic(p)=>print(p)}
print(part(123,0),wide(456,1),upper(7))
print(wide(12,0),part(99,1))
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,"OutOfBounds\n123 𐐨 ABC\n12 abc\n".encode())
            report=self.command("lower",*flags).stdout
            for name in (b"part",b"wide",b"upper"):
                self.assertIn(b"noinline "+name+b", typed argument frame ABI, whole-text result, statically unique result owner",report)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_split_unique_view_list_header",b"<rt_unique_clone_native_text>",
                           b"<rt_unique_clone_native_text16>",b"<rt_unique_case_native_byte>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_get_view_list>",b"<rt_get_view_span>",b"<rt_drop_view_list>",
                           b"<rt_copy_whole_text>",b"<rt_clone>",b"<rt_case>"):
                self.assertNotIn(helper,asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_returned_owner_can_feed_independent_text_transforms(self):
        self.source("""
noinline make(str a,str b) {return a+b}
noinline relay(str a,str b) {return make(a,b)}
noinline work(str a,str b) {
    text=relay(a,b)
    upper=text.upper()
    reversed=text.reversed()
    wide=utf16(text)
    print(text,upper,reversed,wide,sep="|")
}
work("ab","cd")
""")
        for target in ("--target=v1","--target=v3"):
            self.assertEqual(self.command("run",target).stdout,b"abcd|ABCD|dcba|abcd\n")
            report=self.command("lower",target).stdout
            self.assertEqual(report.count(b"statically unique result owner"),2)
            asm=self.command("build","--asm","--no-cache",target).stdout
            for helper in (b"<rt_unique_case_native_byte>",b"<rt_unique_reverse_native_byte>",
                           b"<rt_unique_transcode_native>",b"<rt_drop_unique_whole_text>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
                self.assertNotIn(helper,asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",target)
            self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_native_text_transform_result_failure_cleans_independent_owners(self):
        self.source("""
noinline make(str a,str b) {return a+b}
noinline work(str a,str b) {
    text=make(a,b)
    upper=text.upper()
    reversed=text.reversed()
    wide=utf16(text)
    return text.len()+upper.len()+reversed.len()+wide.len()
}
small() heap(32) {
    match work("ab","cd") {ok(v)=>print(v);err(e)=>print(e)}
}
large() heap(160) {
    match work("ab","cd") {ok(v)=>print(v);err(e)=>print(e)}
}
small()
large()
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\n16\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_drop_unique_whole_text>",asm)
        for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
            self.assertNotIn(helper,asm)

    def test_native_returned_utf16_clone_read_and_transcode(self):
        self.source("""
noinline inspect(tainted utf16 text) {
    print(text,text.len(),text.count(utf16("𐐨")),sep="|")
}
noinline cut(tainted str line) {
    wide=utf16(line)
    return copy(wide[1:3])
}
consume() {
    line=read_line(stdin)
    wide=utf16(line)
    view=wide[1:3]
    inspect(view)
    saved=cut(line)
    inspect(saved)
    print(str(saved),wide)
}
consume()
""")
        self.assertEqual(self.command("run",stdin="a𐐨b\n".encode()).stdout,
                         "𐐨|2|1\n𐐨|2|1\n𐐨 a𐐨b\n".encode())
        report=self.command("lower").stdout
        self.assertIn(b"whole-text result, statically unique result owner",report)
        asm=self.command("build","--asm","--no-cache").stdout
        for helper in (b"<rt_unique_clone_native_text16>",b"<rt_unique_transcode_native>",
                       b"<rt_move_unique_whole_text>",b"<rt_drop_unique_whole_text>"):
            self.assertIn(helper,asm)
        for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
            self.assertNotIn(helper,asm)

    def test_growing_whole_text_join_remaps_dead_self_aliases(self):
        self.source("""
noinline raw(int n) {
    text="x"*n+"a"
    text=text+text+":"+text
    print(text.len(),text[n],text[2*n+1],text[2*n+2],text[-1])
}
noinline wide(int n) {
    text=utf16("x"*n+"𐐨")
    text=text+text+utf16(":")+text
    print(text.len(),text[n:n+2],text[2*n+2:2*n+4],text[2*n+4:2*n+5],text[-2:])
}
n=read_int(stdin)
raw(n)
wide(n)
""")
        for target in ("--target=v1","--target=v3"):
            for n in (1,17,200000):
                self.assertEqual(self.command("run",target,stdin=f"{n}\n".encode()).stdout,
                    f"{3*n+4} 97 97 58 97\n{3*n+7} 𐐨 𐐨 : 𐐨\n".encode())
            asm=self.command("build","--asm","--no-cache",target).stdout
            for helper in (b"<rt_unique_extend_self_parts>",b"<rt_unique_extend_self_parts16>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
                self.assertNotIn(helper,asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",target)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        (self.work/"main").unlink(missing_ok=True)
        self.reject("""
noinline grow(str a,str b) {
    text=a+b
    old=text
    text=text+text+":"+b
    print(old,text)
}
grow("ab","cd")
""","use of moved value")

    def test_growing_self_join_failure_preserves_explicit_snapshot(self):
        self.source("""
noinline grow(str a,str b) {
    text=a+b
    saved=copy(text)
    text=text+text+":"+b
    print(text,saved,sep="|")
    return saved.len()
}
small() heap(32) {
    match grow("ab","cd") {ok(v)=>print(v);err(e)=>print(e)}
}
large() heap(256) {
    match grow("ab","cd") {ok(v)=>print(v);err(e)=>print(e)}
}
small()
large()
""")
        self.assertEqual(self.command("run").stdout,b"OutOfMemory\nabcdabcd:cd|abcd\n4\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_extend_self_parts>",asm)
        for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
            self.assertNotIn(helper,asm)

    def test_dead_piece_list_rebindings_keep_separate_backing_origins(self):
        self.source("""
noinline raw() {
    a=str(read_int(stdin))+",a"
    b=str(read_int(stdin))+",b"
    c=str(read_int(stdin))+",c"
    p=a.split(",")
    old=p[0]
    p=b.split(",")
    previous=p[0]
    p=c.split(",")
    print(old,previous,p[0],p[1])
}
noinline wide() {
    a=utf16(read_line(stdin))
    b=utf16(read_line(stdin))
    p=a.lines()
    old=p[0]
    p=b.lines()
    print(old,p[-1])
}
raw()
wide()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            data="12\n345\n6789\n😀\u0085a\nβ\u0085z\n".encode()
            self.assertEqual(self.command("run",*flags,stdin=data).stdout,"12 345 6789 c\n😀 z\n".encode())
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_split_unique_view_list_header",listing)
            self.assertIn(b"<rt_lines_unique_view_list_header16>",listing)
            for helper in (b"<rt_get_view_list>",b"<rt_get_view_span>",b"<rt_copy_view_list>",b"<rt_drop_view_list>",b"<rt_copy_whole_text>"):
                self.assertNotIn(helper,listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline select(int n,int index) {
    a=str(n)+",x"
    b=str(n+1)+",y"
    p=a.split(",")
    old=p[0]
    p=b.split(",")
    return old.len()+p[index].len()
}
match select(4,9) {ok(v)=>print(v);panic(p)=>print(p)}
print(select(4,0))
""")
        self.assertEqual(self.command("run").stdout,b"OutOfBounds\n2\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_split_unique_view_list_header",listing)
        self.assertNotIn(b"<rt_get_view_list>",listing)
        self.assertNotIn(b"<rt_drop_view_list>",listing)

    def test_view_list_escape_and_replacement_preserve_sources(self):
        self.source("""
noinline piece(int n) {
    source=str(n)+",x"
    parts=source.split(",")
    return copy(parts[0])
}
first=piece(123)
second=piece(456)
print(first,second)
""")
        self.assertEqual(self.command("run").stdout, b"123 456\n")
        asm=self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header", asm)
        self.assertIn(b"<rt_unique_clone_native_text>", asm)
        self.assertNotIn(b"<rt_get_view_list>", asm)
        self.assertNotIn(b"<rt_get_view_span>", asm)
        self.assertNotIn(b"<rt_clone>", asm)
        self.source("""
source=str(read_int(stdin))+",x"
other=str(read_int(stdin))+",y"
parts=source.split(",")
old=parts[0]
parts=other.split(",")
print(old,parts[0])
""")
        self.assertEqual(self.command("run", stdin=b"123\n456\n").stdout, b"123 456\n")
        asm=self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header", asm)
        self.assertNotIn(b"<rt_get_view_list>", asm)
        self.assertNotIn(b"<rt_get_view_span>", asm)
        self.assertNotIn(b"<rt_drop_view_list>", asm)
        self.assertNotIn(b"<rt_copy_whole_text>", asm)
        self.source("""
first=str(read_int(stdin))+",old"
other=str(read_int(stdin))+"new"
parts=first.split(",")
parts[0]=other[0:2]
print(parts[0],parts[1])
""")
        self.assertEqual(self.command("run", stdin=b"12\n34\n").stdout, b"34 old\n")
        asm=self.command("build", "--no-cache", "--asm").stdout
        self.assertNotIn(b"<rt_split_view_list", asm)

    def test_unique_scalar_array_has_no_reference_check(self):
        self.source("""
n=read_int(stdin)
list(int) values=[]
for i in 1..n { values.append(i) }
values[0]=9
values.reverse()
values.insert(0,7)
print(values.pop(),values)
""")
        self.assertEqual(self.command("run", stdin=b"4\n").stdout, b"9 [7, 4, 3, 2]\n")
        self.assertIn(b"OutOfBounds", self.command("run", stdin=b"0\n",status=1).stderr)
        listing = self.command("build", "--no-cache", "--asm").stdout
        for helper in (b"rt_new_unique_packed", b"rt_push_unique_packed", b"rt_reverse_unique_packed",
                       b"rt_insert_unique_packed", b"rt_pop_packed", b"rt_drop_unique_packed",
                       b"rt_release_unique_packed_frame"):
            self.assertIn(b"<" + helper + b">", listing)
        self.assertNotIn(b"<rt_set_packed>", listing)
        self.assertNotIn(b"<rt_copy_packed>", listing)
        main = re.split(rb"\n[A-Za-z_][A-Za-z_0-9]*:\n", listing.split(b"main:\n",1)[1],maxsplit=1)[0]
        self.assertNotIn(b"833a01", main)

    def test_empty_input_split_view(self):
        self.source("""
text=read_line(stdin)
parts=text.split(",")
part=parts[0]
print(part)
""")
        self.assertEqual(self.command("run",stdin=b"\n").stdout,b"\n")
        self.assertEqual(self.command("run",stdin=b"aaa\n").stdout,b"aaa\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertIn(b"<rt_drop_unique_packed>", asm)
        self.assertIn(b"<rt_release_unique_packed_frame>", asm)
        self.assertNotIn(b"<rt_copy_packed>", asm)
        self.assertNotIn(b"<rt_drop_packed>", asm)
        self.assertNotIn(b"<rt_leave_view_lists",asm)
        self.assertLess(asm.index(b"<rt_print_text_span>"), min(asm.index(name) for name in self.native_text_symbols(b"<rt_drop_whole_text>") if name in asm))

    def test_compact_join_view_lists_and_general_fallback(self):
        self.source("""
text=read_line(stdin)
parts=text.split(",")
print(parts.join("/"))
""")
        self.assertEqual(self.command("run", stdin=b"a,b,c\n").stdout, b"a/b/c\n")
        asm = self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_split_unique_view_list_header", asm)
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header>", asm)
        self.assertNotIn(b"<rt_join_borrowed_view_list_header>", asm)
        self.assertIn(b"<rt_drop_unique_whole_text>", asm)
        self.source("""
text=utf16(read_line(stdin))
parts=text.split(utf16(","))
joined=parts.join(utf16("/"))
print(utf8(joined),joined.len())
""")
        self.assertEqual(self.command("run",stdin=b"a,b,c\n").stdout,b"a/b/c 5\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header16>",asm)
        self.assertNotIn(b"<rt_join_borrowed_view_list_header16>",asm)
        self.source("""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
print(parts.join("/"))
""")
        self.assertEqual(self.command("run",stdin=b"xa,b,cy\n").stdout,b"a/b/c\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header>",asm)
        self.assertNotIn(b"<rt_join_view_list_header>",asm)
        self.source(r"""
text=utf16(read_line(stdin))
view=text[1:-1]
parts=view.lines()
print(utf8(parts[0]),utf8(parts.join(utf16("/"))))
""")
        self.assertEqual(self.command("run",stdin="xa\u0085by\n".encode()).stdout,b"a a/b\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_join_unique_borrowed_view_list_header16>",asm)
        self.assertIn(b"<rt_unique_transcode_native>",asm)
        self.assertNotIn(b"<rt_get_view_list>",asm)
        self.assertNotIn(b"<rt_join_view_list_header16>",asm)
        self.source("""
text=read_line(stdin)
parts=text.split(",")
print(parts)
""")
        self.assertEqual(self.command("run", stdin=b"a,b,c\n").stdout, b"[a, b, c]\n")
        self.assertNotIn(b"<rt_split_view_list", self.command("build", "--no-cache", "--asm").stdout)

    def test_link_specializes_diagnostics_only_without_a_custom_producer(self):
        self.source("""
noinline int panic divide(int n) { return floordiv(10,n) }
match divide(read_int(stdin)) { ok(v)=>print(v) panic(e)=>print(e) }
""")
        self.assertEqual(self.command("run",stdin=b"0\n").stdout,b"DivisionByZero\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_fail_code_only>",asm)
        self.assertIn(b"<rt_report_code>",asm)
        self.assertIn(b"<rt_catch_code_span>",asm)
        self.assertNotIn(b"<rt_reason_view_code>",asm)
        self.assertNotIn(b"<rt_report_reason>",asm)
        image=(self.work/"main").read_bytes()
        self.command("build")
        self.command("build")
        self.assertEqual((self.work/"main").read_bytes(),image)
        self.source("""
noinline int panic divide(int n) { if n<0 {panic("custom")}; return floordiv(10,n) }
match divide(read_int(stdin)) { ok(v)=>print(v) panic(e)=>print(e) }
""")
        self.assertEqual(self.command("run",stdin=b"-1\n").stdout,b"custom\n")
        self.assertEqual(self.command("run",stdin=b"0\n").stdout,b"DivisionByZero\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_fail_static_header>",asm)
        self.assertIn(b"<rt_report_header>",asm)
        self.assertNotIn(b"<rt_report_reason>",asm)
        self.assertNotIn(b"<rt_report_code>",asm)

    def test_exact_builtin_reason_bindings_are_native_literals(self):
        self.source("""
noinline int panic divide(int n) { return floordiv(12,n) }
match divide(read_int(stdin)) {
    ok(v)=>print(v)
    panic(DivisionByZero message)=>print(message.len(),message)
}
""")
        self.assertEqual(self.command("run",stdin=b"0\n").stdout,b"14 DivisionByZero\n")
        self.assertEqual(self.command("run",stdin=b"3\n").stdout,b"4\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_catch_discard>",asm)
        self.assertNotIn(b"<rt_catch>",asm)
        self.assertNotIn(b"<rt_reason_view_code>",asm)

    def test_builtin_family_catches_use_immutable_native_spans(self):
        source="""
noinline divide(int n) {return 10%n}
noinline parse(str text) {return int.parse(text)}
noinline show() {
    match divide(0) {ok(v)=>print(v) panic(e)=>print(e,e.len())}
    match parse("bad") {ok(v)=>print(v) err(e)=>print(e,e.len())}
}
show()
"""
        expected=b"DivisionByZero 14\nInvalidInteger 14\n"
        for target in ("v1","v2","v3","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"caught built-in reason as native immutable span"),2)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_catch_code_span>",asm)
            for legacy in (b"rt_catch",b"rt_reason_view",b"rt_reason_view_code",b"rt_copy",b"rt_drop"):
                self.assertNotIn(b"<"+legacy+b">",asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
            # The show function is unchanged, but a new custom reason
            # changes the closed image ABI. Prove its argument is static.
            custom_source=source+"""
noinline custom(str msg) {panic(msg)}
match custom("separate") {panic(e)=>print(e)}
"""
            self.source(custom_source)
            self.assertEqual(self.command("run",*flags).stdout,expected+b"separate\n")
            asm=self.command("build","--asm",*flags).stdout
            self.assertIn(b"<rt_catch_static_header_span>",asm)
            self.assertNotIn(b"<rt_catch_code_span>",asm)
            self.assertNotIn(b"<rt_catch>",asm)
            warm=(self.work/"main").read_bytes()
            self.command("build","--no-cache",*flags)
            self.assertEqual((self.work/"main").read_bytes(),warm)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline divide(int n) {return 10%n}
noinline recover(int n) {return match divide(n) {ok(v)=>str(v) panic(e)=>e}}
print(recover(0),recover(3))
""")
        self.assertEqual(self.command("run").stdout,b"DivisionByZero 1\n")
        self.assertNotIn(b"caught built-in reason as native immutable span",self.command("lower").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_catch>",asm)
        self.assertIn(b"<rt_reason_view_code>",asm)
        self.assertNotIn(b"<rt_catch_code_span>",asm)

    def test_builtin_and_static_reason_span_cache_rejects_dynamic_caller(self):
        source="""
noinline divide(int n) {return 10%n}
noinline show() {
    match divide(0) {ok(v)=>print(v) panic(e)=>print(e,e.len())}
}
show()
noinline custom(str msg) {panic(msg)}
match custom("separate") {panic(e)=>print(e)}
"""
        expected=b"DivisionByZero 14\nseparate\n"
        for target in ("v1","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,expected)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_catch_static_header_span>",asm)
            cold=(self.work/"main").read_bytes()
            self.source(source+"""
n=read_int(stdin)
match custom(str(n)) {panic(e)=>print(e)}
""")
            self.assertEqual(self.command("run",*flags,stdin=b"123\n").stdout,expected+b"123\n")
            asm=self.command("build","--asm",*flags).stdout
            self.assertIn(b"<rt_catch>",asm)
            self.assertNotIn(b"<rt_catch_static_header_span>",asm)
            self.assertNotIn(b"<rt_catch_code_span>",asm)
            warm=(self.work/"main").read_bytes()
            self.command("build","--no-cache",*flags)
            self.assertEqual((self.work/"main").read_bytes(),warm)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_static_header_family_catches_share_native_immutable_spans(self):
        source="""
noinline divide(int n) { if n<0 {panic("custom")}; return floordiv(10,n) }
noinline fail(bool first) {msg="" if first else "alpha";panic(msg)}
noinline show() {
    match divide(-1) {ok(v)=>print(v) panic(e)=>print(e,e.len())}
    match divide(0) {ok(v)=>print(v) panic(e)=>print(e,e.len())}
    match fail(true) {panic(e)=>print(e.len())}
    match fail(false) {panic(e)=>print(e,e.len())}
}
show()
"""
        want=b"custom 6\nDivisionByZero 14\n0\nalpha 5\n"
        for target in ("v1","v2","v3","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,want)
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"caught static reason header as native immutable span"),4)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_catch_static_header_span>",asm)
            self.assertIn(b"<rt_fail_static_header>",asm)
            self.assertNotIn(b"<rt_catch>",asm)
            self.assertNotIn(b"<rt_reason_view_header>",asm)
            self.assertNotIn(b"<rt_fail_owned_header>",asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
            self.source(source+"""
noinline dynamic(int n) {panic("value "+str(n))}
match dynamic(7) {panic(e)=>print(e,e.len())}
""")
            self.assertEqual(self.command("run",*flags).stdout,want+b"value 7 7\n")
            asm=self.command("build","--asm",*flags).stdout
            self.assertIn(b"<rt_catch>",asm)
            self.assertNotIn(b"<rt_catch_static_header_span>",asm)
            warm=(self.work/"main").read_bytes()
            self.command("build","--no-cache",*flags)
            self.assertEqual((self.work/"main").read_bytes(),warm)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline fail() {msg="literal";print([msg]);panic(msg)}
match fail() {panic(e)=>print(e,e.len())}
""")
        self.assertEqual(self.command("run").stdout,b"[literal]\nliteral 7\n")
        asm=self.command("build","--asm").stdout
        self.assertIn(b"<rt_catch>",asm)
        self.assertNotIn(b"<rt_catch_static_header_span>",asm)

    def test_static_failure_reasons_pass_existing_text_headers(self):
        source = """
noinline literal(int n) { if n<0 {panic("static")}; return n }
noinline choose(int n) {
    msg = "negative" if n<0 else "positive"
    if n!=0 { err(msg) }
    return n
}
noinline dynamic(int n) { if n<0 {panic("number "+str(n))}; return n }
match literal(-1) { panic(e)=>print(e) }
match choose(1) { err(e)=>print(e) }
match dynamic(-2) { panic(e)=>print(e) }
"""
        self.source(source)
        self.assertEqual(self.command("run","--no-cache").stdout,b"static\npositive\nnumber -2\n")
        report=self.command("lower","--no-cache").stdout
        self.assertEqual(report.count(b"static failure reason header"),2)
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_fail_static_header>",asm)
        self.assertIn(b"<rt_fail_move_header>",asm)
        self.assertNotIn(b"<rt_fail_owned_header>",asm)
        self.assertNotIn(b"<rt_fail>",asm)
        stack=self.command("stack","--no-cache").stdout.decode()
        for name in ("literal:","choose:"):
            frame=int(next(line.split()[2] for line in stack.splitlines() if line.startswith(name+" frame ")))
            self.assertLessEqual(frame,224)

    def test_owned_failure_reasons_move_header_and_explicit_copy(self):
        self.output("""
noinline make(int n) { return "value "+str(n) }
noinline fail(int n) { msg=make(n); err(msg) }
match fail(42) { err(e)=>print(e) }
match fail(-7) { err(e)=>print(e) }
""", "value 42\nvalue -7\n")
        report=self.command("lower","--no-cache").stdout
        self.assertIn(b"whole-text result",report)
        self.assertIn(b"owned failure reason header",report)
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_fail_move_header>",asm)
        self.assertNotIn(b"<rt_fail_owned_header>",asm)
        self.assertNotIn(b"<rt_fail>",asm)
        self.output("""
noinline sliced(int n) { msg="value "+str(n); panic(copy(msg[6:])) }
noinline borrowed(str msg) { panic(msg) }
match sliced(42) { panic(e)=>print(e) }
match borrowed("literal") { panic(e)=>print(e) }
""", "42\nliteral\n")
        asm=self.command("build","--no-cache","--asm").stdout
        self.assertIn(b"<rt_fail_static_header>",asm)
        self.assertNotIn(b"<rt_fail>",asm)
        self.assertNotIn(b"<rt_report_reason>",asm)
        self.assertIn(b"<rt_report_header>",asm)
        self.assertIn(b"<rt_fail_move_header>",asm)
        self.assertNotIn(b"<rt_fail_owned_header>",asm)

    def test_static_failure_arguments_require_every_call_to_be_immortal(self):
        source="""
noinline borrowed(str msg) { panic(msg) }
match borrowed("literal") { panic(e)=>print(e) }
match borrowed("another") { panic(e)=>print(e) }
"""
        for target in ("v1","v2","v3","v4"):
            flags=("--target="+target,)
            self.source(source)
            self.assertEqual(self.command("run",*flags).stdout,b"literal\nanother\n")
            self.assertIn(b"static failure reason header",self.command("lower",*flags).stdout)
            asm=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_fail_static_header>",asm)
            self.assertIn(b"<rt_catch_static_header_span>",asm)
            self.assertNotIn(b"<rt_fail>",asm)
            self.assertNotIn(b"<rt_report_reason>",asm)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
            self.source(source+"""
let n=read_int(stdin)
match borrowed(str(n)) { panic(e)=>print(e) }
""")
            self.assertEqual(self.command("run",*flags,stdin=b"123\n").stdout,b"literal\nanother\n123\n")
            asm=self.command("build","--asm",*flags).stdout
            self.assertIn(b"<rt_fail>",asm)
            self.assertIn(b"<rt_report_reason>",asm)
            self.assertNotIn(b"<rt_fail_static_header>",asm)
            self.source(source)
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_static_failure_header_grounded_through_direct_calls(self):
        source="""
noinline fail(str msg) {panic(msg)}
noinline relay(str msg) {return fail(msg)}
match relay("hello") {panic(e)=>print(e)}
match fail("world") {panic(e)=>print(e)}
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"hello\nworld\n")
        self.assertIn(b"static failure reason header",self.command("lower").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_fail_static_header>",asm)
        self.assertIn(b"<rt_catch_static_header_span>",asm)
        self.assertNotIn(b"<rt_fail>",asm)
        self.source(source+"""
let n=read_int(stdin)
match relay(str(n)) {panic(e)=>print(e)}
""")
        self.assertEqual(self.command("run",stdin=b"123\n").stdout,b"hello\nworld\n123\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_fail>",asm)
        self.assertNotIn(b"<rt_fail_static_header>",asm)

    def test_mixed_gpr_sse_overflow_and_full_arity(self):
        for count in [1, 2, 6, 13, 14, 15, 16, 17, 18, 19, 20, 31, 63, 64]:
            with self.subTest(count=count):
                source, _, _, expected = mixed(count)
                self.output(source, f"{expected}\n")
                relay = body(self.listing(), "relay")
                self.assertEqual(relay.count("<kernel>"), 1)
                self.assertNotIn("movsd qword", relay)
                if count >= 20:
                    for reg in ["r9", "xmm7", "xmm8"]:
                        self.assertIn(reg, relay)
                    self.assertIn("movss dword", relay)
                self.output(source + "\nprint([1])", f"{expected}\n[1]\n")

    def test_both_directions_with_system_v_c_caller_and_callee(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        source, types, values, expected = mixed(31)
        self.source(source)
        code = self.listing()
        assembly = [".text"]
        for function, label in [("kernel", "compiled"), ("relay", "relay")]:
            assembly.extend([f".globl {label}", f"{label}:"])
            rows = body(code, function).splitlines()
            for line in rows:
                _, raw, operation = line.split(None, 2)
                if operation.startswith("db "):
                    break
                if operation.startswith("call "):
                    self.assertIn("<kernel>", operation)
                    self.assertEqual(len(raw), 10)
                    assembly.append("call probe")
                else:
                    self.assertNotIn("rip", operation)
                    assembly.append(".byte " + ",".join(map(str, bytes.fromhex(raw))))
        assembly.extend(["probe:", "mov %rsp,%rax", "and $15,%eax", "mov %eax,alignment(%rip)", "jmp verify",
                         '.section .note.GNU-stack,"",@progbits'])
        (self.work / "code.S").write_text("\n".join(assembly) + "\n")
        names = {"uint64": "uint64_t", "int64": "int64_t"}
        params = ", ".join(f"{names.get(t, t)} p{j}" for j, t in enumerate(types))
        args = ", ".join(map(str, values))
        constraints = " && ".join(f"p{j} == {v}" for j, v in enumerate(values))
        (self.work / "call.c").write_text(f"""#include <stdint.h>
extern double relay(void);
extern double compiled({params});
int alignment;
double verify({params}) {{
    return {constraints} ? 6.25 : -1.0;
}}
int main(void) {{
    if (compiled({args}) != {expected}) return 1;
    if (relay() != 6.25) return 2;
    if (alignment != 8) return 3;
    return 0;
}}
""")
        subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror", "code.S", "call.c", "-o", "probe"],
                       cwd=self.work, check=True, timeout=15)
        subprocess.run([self.work / "probe"], check=True, timeout=5)

    def test_cycles_duplicate_sources_and_pinned_stack_base(self):
        rng = random.Random(91002)
        order = ["abcabcab", "cabacbca", "abcaabac", "bcacabca", "abcbbaac"]
        order.extend("".join(rng.choices("abc", k=8)) for _ in range(40))
        names = "defghijk"
        params = ", ".join("int " + name for name in names)
        total = " + ".join(f"{j + 1} * {name}" for j, name in enumerate(names))
        values = {"a": -6, "b": 10, "c": 2}
        for start in range(0, len(order), 9):
            source = [f"calc({params}) {{return {total}}}", "caller(int n) {", "edi int a = n - 11",
                      "r8d int b = n + 5", "r9d int c = n - 3", "ebx int keep = n + 61"]
            expected = []
            for row in order[start:start + 9]:
                source.append(f"print(calc({', '.join(row)}), a, b, c, keep)")
                expected.append(f"{sum((j + 1) * values[x] for j, x in enumerate(row))} -6 10 2 66")
            source.extend(["}", "caller(5)"])
            self.output("\n".join(source), "\n".join(expected) + "\n")
            self.assertIn("[rsp", body(self.listing(), "caller"))

    def test_all_widths_boolean_float_results_and_stack_spills(self):
        cases = [
            ("int8", "-128"), ("uint8", "255"), ("int16", "-32768"), ("uint16", "65535"),
            ("int32", "-2147483648"), ("uint32", "4294967295"), ("int64", "-9223372036854775808"),
            ("uint64", "18446744073709551615"), ("bool", "true"), ("float", "-128.125"), ("double", "-0.25"),
        ]
        code, expected = [], []
        for k, (ty, value) in enumerate(cases):
            params = ", ".join(f"{ty} x{i}" for i in range(11))
            args = ", ".join([value] * 11)
            code += [f"f{k}({params}) {{ return x10 if x0 == x1 else x9 }}",
                     f"g{k}() {{return f{k}({args})}}", f"print(g{k}())"]
            expected.append(value)
        source = "\n".join(code)
        self.output(source, "\n".join(expected) + "\n")
        for target in ("v1", "v3"):
            listing = self.listing(target)
            self.assertIn("xmm7", body(listing, "g9"))
            self.assertIn("xmm0", body(listing, "f10"))

    def test_argument_evaluation_order_and_failing_argument(self):
        decls = """value(int x) {print(x);return x}
take(int a, int b, int c) {return a*100 + b*10 + c}
"""
        self.output(decls + "print(take(value(1), value(2), value(3)))", "1\n2\n3\n123\n")
        self.listing()
        self.source(decls + "send(int n) {print(take(value(1), floordiv(value(2), n), value(3)))}\nsend(0)")
        self.listing()
        report = self.command("run", status=1)
        self.assertEqual(report.stdout, b"1\n2\n")
        self.assertIn(b"DivisionByZero", report.stderr)

    def test_scalar_cache_reentry_and_profile_switch(self):
        source, _, _, expected = mixed(23)
        self.source(source)
        first = self.listing()
        self.assertEqual(self.listing(), first)
        self.source(source + "\nprint([3])")
        self.assertIn(b"\nrt_reserve_default:\n", self.command("build", "--asm", "--target=v1").stdout)
        self.source(source)
        self.assertEqual(self.listing(), first)
        self.assertEqual(self.command("build", "--asm", "--target=v1", "--no-cache").stdout.decode(), first)
        qemu = os.getenv("QS_QEMU") or shutil.which("qemu-x86_64")
        if qemu:
            self.assertEqual(subprocess.check_output([qemu, "-cpu", "qemu64", self.work / "main"], timeout=5),
                             f"{expected}\n".encode())
