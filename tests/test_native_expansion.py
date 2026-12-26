import os
import shutil
import struct
import subprocess

from support import CompilerCase


class NativeExpansion(CompilerCase):
    def test_explicit_machine_copies_and_alignment(self):
        program = """STYLE step(wrap int x) { return x * 1664525 + 1013904223 }
kernel(int n, wrap int x) {
    align_loop(32) unroll(FACTOR) for i in 1..n { x = step(x) }
    return x
}
main() { print(kernel(10, 5)) }
"""
        for style in ["inline", "noinline", ""]:
            for count in [1, 2, 3, 8]:
                with self.subTest(style=style, count=count):
                    source = program.replace("STYLE", style).replace("FACTOR", str(count))
                    self.output(source, "-562468857\n")
                    self.command("build")
                    image = (self.work / "main").read_bytes()
                    copies = image.count(struct.pack("<I", 1664525))
                    self.assertEqual(copies, 1 + (count if style == "inline" else 0))
                    lower = self.command("lower").stdout
                    self.assertIn(f"unroll({count}), align_loop(32)".encode(), lower)
                    if style:
                        self.assertIn(f"{style} step".encode(), lower)
                    self.command("fmt")
                    self.command("fmt", "--check")
                    self.assertEqual(self.command("run").stdout, b"-562468857\n")

    def test_all_integer_endpoints_and_tails(self):
        for n in [2, 3, 4, 7, 16, 17]:
            program = []
            expected = []
            for width in [8, 16, 32, 64]:
                for sign in ["", "u"]:
                    ty = f"{sign}int{width}"
                    lo = 0 if sign else -(1 << (width - 1))
                    hi = lo + (1 << width) - 1
                    program.append(f"""
visit_{ty}({ty} lo, {ty} hi) {{
    unroll({n}) for x in lo..hi {{
        print(x)
        x = 0
        continue
    }}
}}
""")
                    cases = [(hi, lo), (lo, lo), (lo, lo + 2 * n), (hi - 2 * n, hi)]
                    cases.extend((hi - k, hi) for k in range(n))
                    if not sign:
                        cases.append((-n, n))
                    for start, stop in cases:
                        program.append(f"visit_{ty}({start}, {stop})")
                        expected.extend(str(x) for x in range(start, stop + 1))
            with self.subTest(n=n):
                self.output("\n".join(program), "\n".join(expected) + "\n")

    def test_complete_uint64_and_int64_domains_with_break(self):
        for n in [2, 3, 4, 9, 16, 17]:
            with self.subTest(n=n):
                self.output(f"""
visit(int64 lo, int64 hi) {{
    unroll({n}) for x in lo..hi {{ print(x); if x == lo + 2 {{ break }} }}
}}
visit_u(uint64 lo, uint64 hi) {{
    unroll({n}) for x in lo..hi {{ print(x); if x == lo + 2 {{ break }} }}
}}
visit(-9223372036854775808, 9223372036854775807)
visit_u(0, 18446744073709551615)
""", "-9223372036854775808\n-9223372036854775807\n-9223372036854775806\n0\n1\n2\n")

    def test_peeled_ranges_and_cursor_remainders(self):
        for peel, factor in [(1, 0), (3, 1), (7, 2), (2, 3), (3, 8), (5, 16), (2, 17)]:
            hint = f"peel({peel})"
            if factor:
                hint += f" unroll({factor})"
            program = f"""
visit(list(int) xs) {{
    {hint} for x in xs {{
        if x == 5 {{ continue }}
        print(x)
    }}
}}
check(int n) {{
    xs = [2 * i - 3 for i in 1..n]
    {hint} for x in xs {{ print(x) }}
    visit(xs[:])
    {hint} for x in xs {{ x *= 2 }}
    print(xs)
    {hint} for i in 1..n {{ print(i) }}
}}
for n in 0..40 {{ check(n) }}
"""
            expected = []
            for n in range(41):
                xs = [2 * i - 3 for i in range(1, n + 1)]
                expected.extend(str(x) for x in xs)
                expected.extend(str(x) for x in xs if x != 5)
                expected.append(str([x * 2 for x in xs]))
                expected.extend(str(i) for i in range(1, n + 1))
            with self.subTest(peel=peel, factor=factor):
                self.output(program, "\n".join(expected) + "\n")

    def test_peel_full_width_boundaries(self):
        for ty, lo in [("int64", -(1 << 63)), ("uint64", 0)]:
            hi = lo + (1 << 64) - 1
            program = [f"""
visit({ty} a, {ty} b) {{
    peel(5) unroll(3) for x in a..b {{
        print(x)
        if x - a == 13 {{ break }}
    }}
}}
"""]
            expected = []
            for a, b in [(lo, hi), (hi, lo), (hi, hi), (lo, lo + 3), (hi - 7, hi), (lo, lo + 15)]:
                program.append(f"visit({a}, {b})")
                expected.extend(str(x) for x in range(a, min(a + 13, b) + 1))
            with self.subTest(ty=ty):
                self.output("\n".join(program), "\n".join(expected) + "\n")

    def test_peel_nested_loops_runtime_control_and_call_order(self):
        program = """
test_limit(int j, int n) { print(j, n); return j <= n }
inline visit(int n) {
    xs = ["a", "b", "c", "d"]
    i = 0
    peel(3) while test_limit(i, n) bound(7) {
        i++
        if unlikely i == 3 { continue }
        peel(2) unroll(3) for (j = 0; test_limit(j, i); j++) {
            if j == 4 { break }
            if likely j == 2 { continue }
            print(xs[j])
        }
        if i == 5 && n == 5 { return "done" }
    }
    return "end"
}
peel(2) unroll(3) for n in -1..8 {
    match visit(n) { ok(s) => print(s) panic(p) => print(p) }
}
"""
        regular = program.replace("peel(2)", "").replace("peel(3)", "").replace("unroll(3)", "")
        self.source(regular.replace("inline", "noinline"))
        expected = self.command("run").stdout
        self.assertIn(b"LoopBoundExceeded", expected)
        self.source(program)
        self.assertEqual(self.command("run").stdout, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected)

    def test_peel_machine_copies_alignment_and_incremental(self):
        base = """
kernel(wrap int x, int n) {
    align_loop(32) peel(COUNT) unroll(3) for i in 1..n { x = x * 1664525 + 1013904223 }
    return x
}
main() { print(kernel(5, 10)) }
"""
        for count in [1, 3, 8, 3, 1]:
            self.source(base.replace("COUNT", str(count)))
            self.command("build", "-j", "3")
            binary = self.work / "main"
            warm = binary.read_bytes()
            with self.subTest(count=count):
                self.assertEqual(warm.count(struct.pack("<I", 1664525)), count + 3)
                self.assertEqual(subprocess.check_output([binary], timeout=5), b"-562468857\n")
                self.command("build", "--no-cache", "-j", "1")
                self.assertEqual(warm, binary.read_bytes())
                hint = f"peel({count}), unroll(3), align_loop(32)".encode()
                self.assertIn(hint, self.command("lower").stdout)
                self.assertIn(hint, self.command("hints", "cpu").stdout)
        self.source(base.replace("COUNT", "9"))
        self.assertIn(b"lowering #1  peel(1), unroll(3), align_loop(32) -> peel(9), unroll(3), align_loop(32)",
                      self.command("build", "--diff").stdout)

    def test_cursor_stride_aliasing_and_managed_values(self):
        for n in [2, 3, 4, 5, 8, 16, 18]:
            with self.subTest(n=n):
                source = f"""
inline echo(str s) {{ return s + "!" }}
visit(list(int) xs) {{
    unroll({n}) for x in xs {{
        if unlikely x == 3 {{ continue }}
        print(x)
    }}
}}
items = [i for i in 0..31]
visit(items[:])
visit(items[:])
visit(items[2:2])
before = copy(items)
unroll({n}) for x in items {{
    x *= 2
    if x == 10 {{ break }}
}}
print(items[:8], before[:8])
unroll({n}) for s in ["a", "b", "c", "d", "e"] {{ print(echo(s)) }}
unroll({n}) for c in "abc" {{ print(c) }}
"""
                values = list(range(32))
                order = [x for x in values + values if x != 3]
                self.output(source, "".join(f"{x}\n" for x in order) +
                            "[0, 2, 4, 6, 8, 10, 6, 7] [0, 1, 2, 3, 4, 5, 6, 7]\na!\nb!\nc!\nd!\ne!\n97\n98\n99\n")

    def test_nested_loops_and_conditional_returns(self):
        program = """
inline step(int x, int y) {
    if unlikely x < 0 { return 0 }
    if likely y < 10 { return x - y }
    return x + y
}
inline sum(int n) {
    total = 0
    unroll(3) for i in -3..n {
        if i == 4 { continue }
        unroll(4) for (j = 0; j < 16; j++) {
            if unlikely j == 2 { continue }
            if j > n { break }
            total += step(i, j)
            if total > 100 { return total }
        }
    }
    unroll(3) while total > 0 { total--; if total == 10 { break } }
    return total
}
unroll(2) for n in -6..20 { print(sum(n)) }
"""
        self.source(program.replace("inline", "noinline").replace("unroll(3)", "")
                    .replace("unroll(2)", "").replace("unroll(4)", ""))
        reference = self.command("run").stdout
        self.source(program)
        self.assertEqual(self.command("run", "-j", "3").stdout, reference)

    def test_inlined_outcomes_drop_managed_temporaries(self):
        self.output("""
struct Box { str text; int id }
inline box(str text, int id) { return Box(text + "!", id) }
inline render(Box b) {
    if b.id == -1 { return none }
    if b.id == -2 { panic(b.text) }
    return b.text
}
get(list(str) xs, int n) inline {
    if unlikely n < 0 { return render(box("negative", n)) }
    return render(box(xs[n], n))
}
inline outer(list(str) xs, int n) { return get(xs, n) ?? "empty" }
xs = ["a", "b", "c"]
unroll(3) for n in -2..4 {
    match outer(xs, n) {
        ok(x) => print(x)
        panic(p) => print("panic", p)
        err(e) => print("err", e)
    }
}
print(xs)
""", "panic negative!\nempty\na!\nb!\nc!\npanic OutOfBounds\npanic OutOfBounds\n[a, b, c]\n")

    def test_argument_order_single_evaluation_and_copy(self):
        self.output("""
noinline mark(int n) { print(n); return n }
inline sequence(int a, int b, int c) { a += b; return a + c }
inline change(list(int) xs) { xs[0] = 9; return xs }
xs = [0, 1, 2]
print(sequence(c=mark(1), a=mark(2), b=mark(3)))
print(change(xs), xs)
""", "1\n2\n3\n6\n[9, 1, 2] [0, 1, 2]\n")

    def test_bound_invariant_and_precheck(self):
        self.output("""
inline divide(int x) {
    precheck (x != 0) { return floordiv(20, x) }
}
inline loop(int n) {
    total = 0
    unroll(4) for i in 1..n bound(5) invariant total >= 0 {
        total += divide(i)
    }
    return total
}
match loop(5) { ok(x) => print(x) panic(p) => print(p) }
match loop(6) { ok(x) => print(x) panic(p) => print(p) }
match divide(0) { ok(x) => print(x) panic(p) => print(p) }
""", "45\nLoopBoundExceeded\nPrecheckFailed\n")

    def test_specialized_vectors_and_inactive_features(self):
        self.source("""
inline evaluate(float8 v) { return fma(v, v, -v) }
inline bits(int x) { return popcount(x) }
inline discarded(int x) { return tzcnt(x) + (int) cpu.cores.p }
if false { print(discarded(5)) }
dispatch(v3, default) {
    v = float8(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0)
    unroll(3) for n in 1..4 { print(evaluate(v).sum(), bits(n)) }
}
""")
        answer = b"168.0 1\n168.0 1\n168.0 2\n168.0 1\n"
        self.assertEqual(self.command("run", "--target=v1").stdout, answer)
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.assertFalse(b"UnsupportedCpu" in image)
        self.assertFalse(b"/sys/devices" in image)
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("qemu-x86_64 is unavailable")
        for model in ["qemu64", "Nehalem", "max,-avx2", "max,-fma", "max"]:
            with self.subTest(model=model):
                self.assertEqual(subprocess.check_output([emulator, "-cpu", model, self.work / "main"],
                                                         timeout=10), answer)

    def test_generic_arguments_and_fixed_format_scratch(self):
        self.output("""
generic T
inline T identity(T x) { return x }
inline show(int n) { print(f"<{n}>", f"[{n * n}]") }
inline joined(str a, str b) { return a + "-" + b + "!" }
unroll(3) for n in 1..7 { show(identity(n)) }
print(identity(joined("abc", "xyz")), identity([7, 8, 9]), identity(3.0))
""", "".join(f"<{n}> [{n*n}]\n" for n in range(1, 8)) + "abc-xyz! [7, 8, 9] 3.0\n")
        for profile in ("v1","v3"):
            flags=("--target="+profile,)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            self.assertIn(b"<rt_move_unique_whole_text>",listing)
            self.assertIn(b"<rt_move_unique_packed>",listing)
            for helper in (b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_move_whole_text>",
                           b"<rt_copy_packed>",b"<rt_drop_packed>",b"<rt_move_packed>"):
                self.assertNotIn(helper,listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)

    def test_inline_owned_packets_keep_live_arguments_and_failure_cleanup(self):
        self.source("""
generic T
inline T choose(T a,T b,bool left) { if left {return a}; return b }
inline check(str text,int index) {return (int)text[index]}
inline lists(list(int) x) {return x}
run(int n) {
    first=str(n)+"abc"
    second=str(n)+"xyz"
    a=choose(first,second,true)
    b=choose(first,second,false)
    values=lists([n,2,3])
    values.append(4)
    print(first,second,a,b,values)
    return check(choose(first,second,true),n)
}
match run(99) {ok(v)=>print(v);panic(p)=>print(p)}
print(run(1))
""")
        expected=b"99abc 99xyz 99abc 99xyz [99, 2, 3, 4]\nOutOfBounds\n1abc 1xyz 1abc 1xyz [1, 2, 3, 4]\n97\n"
        for profile in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+profile).stdout,expected)

    def test_hints_preserve_code_and_respect_noinline(self):
        self.source("""
inc(int n) { return n + 1 }
noinline stay(int n) { return n + 2 }
inline sub(int n) { return n - 1 }
total = 0
for i in 1..10 { total += inc(i) }
for i in 1..10 { total += stay(i) }
unroll(3) for i in 1..10 { total += sub(i) }
for i in 1..10 { total += i }
print(total)
""")
        self.command("build")
        image = (self.work / "main").read_bytes()
        report = self.command("hints", "cpu").stdout
        self.assertIn(b"unroll(3)", report)
        self.assertIn(b"inline sub", report)
        self.assertIn(b"noinline stay", report)
        self.assertIn(b"Measure unroll(4)", report)
        self.assertIn(b"Small loop call to inc", report)
        self.assertNotIn(b"Small loop call to stay", report)
        self.command("build", "--no-cache")
        self.assertEqual(image, (self.work / "main").read_bytes())

    def test_incremental_transitive_edits_and_relocations(self):
        base = """inline inc(int x) { return x + VALUE }
noinline left(int x) { return x * 3 }
noinline right(int x) { return x + 10 }
inline wrap_inc(int x) {
    if unlikely x < 5 { return left(inc(x)) }
    return right(inc(x))
}
main() {
    unroll(3) for i in 1..10 { print(wrap_inc(i)) }
}
"""
        for k in [1, 2, 2, 17]:
            with self.subTest(k=k):
                source = base.replace("VALUE", str(k))
                self.source(source)
                self.command("build", "--timings", "-j", "3")
                binary = self.work / "main"
                expected = [(i + k) * 3 if i < 5 else i + k + 10 for i in range(1, 11)]
                self.assertEqual(list(map(int, subprocess.check_output([binary], timeout=5).split())), expected)
                image = binary.read_bytes()
                self.command("build", "--no-cache", "-j", "1")
                self.assertEqual(image, binary.read_bytes())
                self.source(source + "\n")
                log = self.command("build", "--timings", "-j", "2").stderr
                self.assertIn(b"reused syntax 5   checked 5   encoded 5", log)
                self.assertEqual(image, binary.read_bytes())

    def test_error_lines_across_modules_and_rebuilds(self):
        module = self.work / "operations.q"
        self.source('#import "operations.q" as ops\nprint(ops.outer(2147483647))')
        for lines in [0, 1, 4]:
            with self.subTest(lines=lines):
                module.write_text("\n" * lines + """inline inc(int n) {
    return n + 1
}
inline outer(int n) { return inc(n) }
""")
                result = self.command("run", status=1)
                self.assertIn(f"panic at line {lines + 2}: IntegerOverflow".encode(), result.stderr)

    def test_exported_integer_boundary(self):
        self.source("""inline int panic(IntegerOverflow) increase(int n) { return n + 1 }
int panic(IntegerOverflow) known() { return increase(7) }
int panic(IntegerOverflow) twice(int x) { return increase(increase(x)) }
""")
        (self.work / "host.c").write_text("""
#include "libinc.h"
int main(void) {
    if (known().value.ok != 8 || twice(3).value.ok != 5) return 1;
    increase_result one = increase(INT32_MAX);
    if (one.tag != INCREASE_PANIC_INTEGER_OVERFLOW || one.value.integer_overflow.line != 1) return 2;
    twice_result two = twice(INT32_MAX - 1);
    if (two.tag != TWICE_PANIC_INTEGER_OVERFLOW || two.value.integer_overflow.line != 1) return 3;
    return 0;
}
""")
        self.command("build", "--lib", "archive", "main.q", "-o", "libinc.a")
        subprocess.run(["cc", "-std=c17", "-Wall", "-Wextra", "-Werror", "host.c", "libinc.a",
                        "-o", "host"], cwd=self.work, check=True, timeout=10)
        subprocess.run([self.work / "host"], check=True, timeout=10)

    def test_expansion_limits_and_illegal_directives(self):
        for program, message in [
            ("unroll(0) while true {}", "factor"),
            ("unroll(1025) while false {}", "factor"),
            ("unroll(1.2) while false {}", "constant limit"),
            ("unroll(2) if true {}", "requires a loop"),
            ("unroll(2) unroll(2) while false {}", "duplicate unroll"),
            ("peel(0) while true {}", "factor"),
            ("peel(1025) for _ in 0..1 {}", "factor"),
            ("peel(1.2) while false {}", "constant limit"),
            ("peel(2) if true {}", "requires a loop"),
            ("peel(2) peel(1) while false {}", "duplicate peel"),
            ("peel(1024) while false { peel(1024) while false {} }", "expansion"),
            ("inline noinline f() { return 2 }", "conflicting inline"),
            ("f() inline inline { return 1 }", "conflicting inline"),
            ("inline f() stack(4096) { return 1 }", "resource limit"),
            ("inline int panic f(int n) { return f(n) }", "recursive"),
            ("inline f(int x) target(v3, default) { return x }\nprint(f(1))", "dynamically dispatched"),
            ("unroll(1024) while false { unroll(1024) while false {} }", "expansion"),
        ]:
            with self.subTest(program=program):
                self.reject(program, message)
