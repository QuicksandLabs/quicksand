import json
import random
import shutil
import subprocess

from support import CompilerCase, ROOT
from test_native_abi import body


def tags(ty, values):
    labels = [f"Arm{j}" for j in range(len(values))]
    fields = "; ".join(f"{name}(int n) = {key}" for name, key in zip(labels, values))
    tests = "\n".join(f"{labels[j]}(n) => n+{j}" for j in reversed(range(len(values))))
    program = f"""{ty} union Choice {{ {fields} }}
choose(Choice input) {{
    return match input {{
        {tests}
    }}
}}
"""
    program += "\n".join(f"print(choose({name}(17)))" for name in labels)
    expected = "".join(f"{17 + j}\n" for j in range(len(values)))
    return program, expected


class TagDispatch(CompilerCase):
    def listing(self, *args):
        return self.command("build", "--asm", *args).stdout.decode()

    def test_threshold_declared_order_and_wildcard(self):
        for count in (1, 2, 3, 4, 5, 6, 12, 64):
            with self.subTest(count=count):
                source, expected = tags("uint8", range(count))
                self.output(source, expected)
                code = body(self.listing(), "choose")
                self.assertEqual(code.count("jmp rcx"), int(count > 4))
                self.assertNotRegex(code, r"<rt_(?:enter|leave|drop|copy)>")
                self.assertEqual(self.command("lower").stdout.count(b"checked tag jump table"), int(count > 4))
                if count > 4:
                    self.assertIn("movsxd rcx, dword [rdx+rax*4]", code)
                    self.assertIn("ja ", code)
                    self.assertRegex(code, r"<rt_fail_code(?:_only)?>")
                    self.assertIn("checked tag jump table", self.command("explicit", "--level", "all").stdout.decode())
        self.output("""union Mode { A(); B(); C(); D(); E(); F(); G(); H() }
rank(Mode mode) {
    return match mode {
        C | B => 1
        E => 2
        A => 3
        G => 4
        _ => 5
    }
}
print(rank(A()), rank(B()), rank(C()), rank(D()), rank(E()), rank(F()), rank(G()), rank(H()))
""", "3 1 1 5 2 5 4 5\n")
        self.assertIn("jmp rcx", body(self.listing(), "rank"))

    def test_dense_sparse_wrapping_and_endpoint_tags(self):
        rng = random.Random(778822)
        for bits in (8, 16, 32, 64):
            for unsigned in (False, True):
                ty = ("u" if unsigned else "") + f"int{bits}"
                lo = 0 if unsigned else -(1 << (bits-1))
                hi = lo + (1 << bits) - 1
                sets = [
                    [lo, lo+2, lo+1, lo+3, lo+4],
                    [hi-j for j in (1, 0, 6, 2, 5)],
                    [lo, lo+1, hi, hi-1, lo+8, hi-3, lo+12],
                ]
                if not unsigned:
                    sets.append([0, -1, 3, -3, 1, -2])
                sets.append(rng.sample(range(lo, min(lo + 200, hi)), 64))
                for keys in sets:
                    with self.subTest(ty=ty, count=len(keys)):
                        source, expected = tags(ty, keys)
                        self.output(source, expected)
                        code = body(self.listing("--target=v1"), "choose")
                        self.assertIn("jmp rcx", code)
                        if len(keys) == 64:
                            self.assertEqual(code.count("cmovae"), 6)
                            self.assertIn("cmp rcx, qword [rdx+rax*8]", code)

    def test_invalid_native_input_is_checked_before_selecting_payload(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        for keys in ([0, 1, 3, 4, 5], [17, -2, -(1 << 63), (1 << 63) - 1, 1, 256]):
            with self.subTest(keys=keys):
                self.source(tags("int64", keys)[0])
                lines = body(self.listing("--target=v1"), "choose")
                entry = int(lines.split()[0], 16)
                self.native_entries({"choose": entry})
                raw = ", ".join(f"UINT64_C({k & ((1 << 64) - 1)})" for k in keys)
                (self.work / "input.c").write_text(f"""#include "runtime.h"
extern int choose(State *, Value *, Value *);
int main(void) {{
    uint64_t keys[] = {{{raw}}};
    for (unsigned n = 0; n < 4096; ++n) {{
        uint64_t key = n < {len(keys)} ? keys[n] : n < 2048 ? (uint64_t)n - 7 : UINT64_C(113557) * n;
        State s = {{0}};
        Value args[] = {{{{.bits=key}}, {{.bits=52}}}};
        Value result = {{0}};
        int status = choose(&s, &result, args);
        unsigned index = 0;
        while (index < {len(keys)} && keys[index] != key) ++index;
        if (index == {len(keys)}) {{
            if (status != ERROR || s.problem != E_ENCODING || s.line != 3 || result.bits) return 1;
        }} else if (status || result.bits != 52 + index) return 2;
        if (s.stack || s.frame || s.heap || args[0].bits != key || args[1].bits != 52) return 3;
    }}
    return 0;
}}
""")
                subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror",
                                "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "input.c", "-o", "input"],
                               cwd=self.work, check=True, timeout=15)
                subprocess.run([self.work / "input"], check=True, timeout=5)

    def test_shared_patterns_guard_effects_and_reentry(self):
        source = """union Event { A(int n); B(int n); C(int n); D(int n); E(int n); F(int n) }
probe(int n) { print(n); return n > 7 }
pick(Event e) {
    return match e {
        unlikely C(x) | B(x) if probe(x) => 11
        A(0) => 22
        likely A(x) | D(x) if probe(x+1) => 33
        B(_) => 44
        _ if probe(5) => 55
        E(_) | F(_) => 66
        _ => 77
    }
}
print(pick(A(0)))
print(pick(B(2)))
print(pick(C(8)))
print(pick(A(7)))
print(pick(D(1)))
print(pick(F(5)))
"""
        expected = "22\n2\n44\n8\n11\n8\n33\n2\n5\n77\n5\n66\n"
        self.output(source, expected)
        a = self.listing("-j1")
        self.assertIn("jmp rcx", body(a, "pick"))
        self.assertEqual(a, self.listing("-j4", "--no-cache"))
        self.assertEqual(a, self.listing("-j2"))

    def test_mixed_storage_and_nonselected_cleanup(self):
        self.output("""union Action { Hold(list(str) v); Pair(str a, str b); Word(str msg); Number(int n); Stop() }
take(Action a, str x, str y, list(int) ns) {
    return match a {
        Hold(v) => v[0] + x
        Pair(a1,a2) => a1+a2
        Word(w) => y + w
        Number(n) => str(ns[0]+n)
        Stop => "end"
    }
}
for i in 1..100 {
    data = str(i)
    a = Hold([data])
    assert take(a, "!", data, [i]) == data+"!"
    a = Pair(data, "q")
    assert take(a, data, "!", [i]) == data+"q"
    a = Word(data)
    assert take(a, data, "!", [i]) == "!"+data
    a = Number(i)
    assert take(a, data, data, [i]) == str(2*i)
    a = Stop()
    assert take(a, data, data, [i]) == "end"
}
print(100)
""", "100\n")
        code = body(self.listing(), "take")
        self.assertIn("jmp rcx", code)
        self.assertIn("<rt_drop>", code)

    def test_packed_nested_tag_and_shared_patterns(self):
        self.output("""union Atom { Red(); Green(int n); Blue() }
union Shape { Item(Atom x); Pair(int x, int y); End(); Start(); Advance(int v) }
read(Shape p) {
    return match p {
        Item(Red()) => -1
        Item(Green(n)) | Advance(n) => n
        Item(Blue()) => -2
        Pair(x, y) => x+y
        Start => 10
        End => 20
    }
}
print(read(Item(Red())), read(Item(Green(8))), read(Item(Blue())), read(Advance(-8)))
print(read(Pair(3,4)), read(Start()), read(End()))
""", "-1 8 -2 -8\n7 10 20\n")
        self.assertIn("jmp rcx", body(self.listing(), "read"))

    def test_disjoint_numeric_payloads_repeated_assignment_and_multiple_tables(self):
        self.output("""union Token { Empty(); Flag(bool b); Neg(int8 n); Large(uint64 v); Real(float f); Pair(double a, double b) }
verify(Token t) {
    bit = match t {
        Flag(b) => b
        Neg(n) => n == -128
        Large(v) => v == 18446744073709551615
        Real(f) => f == -3.125
        Pair(a, b) => a + b == 0.5
        Empty => true
    }
    score = match t {
        Empty => 0
        Flag(_) => 1
        Neg(_) => 2
        Large(_) => 3
        Real(_) => 4
        Pair(_, _) => 5
    }
    assert bit
    return score
}
for i in 1..200 {
    t = Pair(2.25, -1.75)
    assert verify(t) == 5
    t = Neg(-128)
    assert verify(t) == 2
    t = Large(18446744073709551615)
    assert verify(t) == 3
    t = Empty()
    assert verify(t) == 0
    t = Real(-3.125)
    assert verify(t) == 4
    t = Flag(true)
    assert verify(t) == 1
}
print(1)
""", "1\n")
        code = body(self.listing(), "verify")
        self.assertEqual(code.count("jmp rcx"), 2)
        self.assertNotRegex(code, r"<rt_(?:drop|copy)>")

    def test_fixed_storage_does_not_become_scalar_payload(self):
        self.output("""union Choice { Frame(int a[3]); Name(str[5] s); Count(int n); Yes(); No(); Pair(str a, int b) }
read(Choice x) {
    return match x {
        Frame(a) => a[0] + a[-1]
        Name(s) => (int) s.len()
        Count(n) => n
        Yes => 1
        No => 0
        Pair(a,b) => (int) a.len() + b
    }
}
for i in 1..200 {
    x = Frame([i, i + 1, i + 2])
    assert read(x) == i + i + 2
    x = Name("hello")
    assert read(x) == 5
    x = Count(i)
    assert read(x) == i
    x = Pair(str(i), i)
    assert read(x) == (int) str(i).len() + i
    x = No()
    assert read(x) == 0
}
print(read(Yes()))
""", "1\n")
        self.assertIn("jmp rcx", body(self.listing(), "read"))

    def test_plan_does_not_override_source_diagnostics(self):
        source = tags("uint16", [1, 2, 3, 4, 5, 6])[0]
        for pattern, message in [("Arm4(n)", "duplicate or unreachable variant"),
                                 ("Arm5()", "needs 1 fields"),
                                 ("Arm5(n, a)", "too many fields"),
                                 ("Absent(n)", "unknown variant")]:
            with self.subTest(pattern=pattern):
                self.reject(source.replace("Arm5(n)", pattern), message)

    def test_coverage_retains_match_arm_counts(self):
        self.source("""union Mode { P(int n); Q(); R(); S(); T() }
take(Mode m) {
    return match m {
        P(n) if n > 0 => n
        Q => 6
        R => 7
        S => 8
        T => 9
        _ => 10
    }
}
test "exercise" {
    assert take(P(4)) == 4
    assert take(P(0)) == 10
    assert take(Q()) == 6
    assert take(T()) == 9
}
print(take(R()))
""")
        self.command("test")
        self.assertIn("jmp rcx", body(self.listing(), "take"))
        report = json.loads(self.command("cover", "--format=json").stdout)["coverage"]
        self.assertEqual([item["hits"] for item in report if item["kind"] == "arm"], [1, 1, 0, 0, 1, 1])
        self.assertEqual(self.command("run").stdout, b"7\n")

    def test_inline_unroll_and_aligned_loops(self):
        program = """union Op { A(); B(); C(); D(); E(); F() }
inline digit(Op op) {
    return match op {
        A => 1
        B => 2
        C => 3
        D => 4
        E => 5
        F => 6
    }
}
work(Op op, int n) {
    saved1 int sum=0
    ALIGN unroll(3) for i in 1..n { sum += digit(op) }
    return sum
}
print(work(C(),17),work(F(),40),work(A(),1))
"""
        for align in ("", "align_loop(32)"):
            self.output(program.replace("ALIGN", align), "51 240 1\n")
            self.assertGreaterEqual(body(self.listing(), "work").count("jmp rcx"), 3)
