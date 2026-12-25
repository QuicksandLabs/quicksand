import re
import math
import os
import random
import resource
import struct
import subprocess

from support import CompilerCase, ROOT


class Compiler(CompilerCase):
    def test_l01_l02(self):
        self.output('x = 7 // 2\ns = "https://example.test/a"\nprint(x, s)', "7 https://example.test/a\n")

    def test_l03(self):
        self.reject("x = 7 div 2", "floordiv")

    def test_floordiv_call(self):
        self.output("print(floordiv(10,5), floordiv(floordiv(17, 2), -3))", "2 -3\n")
        self.output("next(x) { print(x); return x }\nprint(floordiv(next(7), next(-2)))", "7\n-2\n-4\n")
        for args in ["", "1", "1,2,3", "a=4,b=2"]:
            self.reject(f"print(floordiv({args}))", "two positional arguments")
        for text, hint in [
            ("10 floordiv 5", "floordiv(10, 5)"), ("print(10 floordiv 5)", "floordiv(10, 5)"),
            ("a = 4 div 2", "floordiv(4, 2)"), ("x = 7 floordiv(1)", "floordiv(7, 1)"),
            ("x = 7 div 2", "floordiv(7, 2)"), ("n = 9\nx = (n + 1) div -n", "floordiv(n + 1, -n)"),
            ("a = 2\nx = a * 7 div a", "floordiv(a * 7, a)"), ("x = 1 + 7 div 2", "floordiv(7, 2)"),
            ("xs = [8]\nx = xs[0] floordiv xs.len()", "floordiv(xs[0], xs.len())"), ("x = 7 div", "floordiv(a, b)"),
        ]:
            self.reject(text, f"use {hint} for floor division")
        self.reject('print(floordiv("one", "two"))', "not defined")
        self.source("x=floordiv (10,-5)")
        self.command("fmt")
        self.assertEqual(self.path.read_text(), "x = floordiv(10, -5)\n")

    def test_l04_l05(self):
        self.output("print(floordiv(15, 4) * 2 + 1, 7 / 2, (int) (7 / 2))", "7 3.5 3\n")
        self.reject("int x = 7 / 2", "floordiv")
        self.source("half(int x) { return x / 2 }\nprint(half(7))")
        self.assertIn(b"double half(int x)", self.command("lower").stdout)

    def test_l06_l07(self):
        self.output("print(floordiv(-7, 2), -7 % 2, floordiv(7, -2), 7 % -2, floordiv(7.5, 2))",
                    "-4 1 -4 -1 3.0\n")

    def test_l08(self):
        self.output("""
divmod(int a, int b) {
    match floordiv(a, b) {
        ok(x) => print(x)
        panic(e) => print(e)
    }
    print(a % b)
}
wrapping(wrap int a, wrap int b) { return floordiv(a, b) }
divmod(-2147483648, -1)
print(wrapping(-2147483648, -1))
""", "IntegerOverflow\n0\n-2147483648\n")

    def test_l09(self):
        for expr in ["7 / b", "floordiv(7, b)", "7 % b"]:
            with self.subTest(expr=expr):
                self.fails(f"q(int b) {{ return {expr} }}\nprint(q(0))", "DivisionByZero")
                self.output(f"""q(int b) {{ return {expr} }}
match q(0) {{ ok(_) => print("wrong") panic(e) => print(e) }}
print("continued")
""", "DivisionByZero\ncontinued\n")

    def test_l10(self):
        self.output("""
next() { print("once"); return 3 }
stop() { panic("evaluated") }
print(0 < next() < 5, 5 < next() < next())
print(true || next() == 1, false && next() == 2)
print(7 if true else stop())
""", "once\nonce\ntrue false\ntrue false\n7\n")

    def test_l11_l12(self):
        for text in ["let n = 1\nm = n", "x = 0\nif true { mut y = 1 }"]:
            self.reject(text, "implicit declaration")
        self.reject("if true { x = 1 }\nreturn x", "undefined name")
        self.reject("while false { y = 1 }\nprint(y)", "undefined name")
        self.reject("for (i = 0; i < 0; i++) {}\nprint(i)", "undefined name")

    def test_l13(self):
        self.output("""
utf8 s = "é日"
print(s.len(), s[0], s[1], s[2:])
match s[0:1] { ok(x) => print(x) err(e) => print(e) }
""", "5 195 169 日\nInvalidEncoding\n")
        self.reject('utf8 s = "é"\nprint(s[::-1])', "slice steps are not supported")
        self.reject('utf8 s = "é"\ni = 1\nprint(s[::i])', "slice steps are not supported")
        self.reject(r'utf8 x = "\xff"', "not valid utf8")
        self.reject('ascii x = "ç"', "not valid ascii")

    def test_l14(self):
        self.output("""
a = [1, 2]
b = a[:]
b[0] = 9
c = a[:]
c.reverse()
a[-1] += 3
print(a, b, c)
""", "[1, 5] [9, 2] [2, 1]\n")

    def test_c01(self):
        self.reject("int twice(int x) { return x + x }", "panic")
        self.output("int panic twice(int x) { return x + x }\nprint(twice(17))", "34\n")
        self.reject("int a(int x) { return b(x) }\nb(int y) { return y * y }", "panic")
        self.reject('int x() { return err("bad") }', "err")
        self.reject("int x() { return none }", "add '?'")

    def test_c02(self):
        self.output("""
lookup(int n) {
    if n == 0 { return none }
    if n == 1 { return err("preserved error") }
    if n == 2 { panic("preserved panic") }
    return n
}
fallback() { print("fallback"); return -1 }
for i in 0..3 {
    match lookup(i) ?? fallback() {
        ok(x) => print(x)
        err(e) => print(e)
        panic(e) => print(e)
    }
}
""", "fallback\n-1\npreserved error\npreserved panic\n3\n")

    def test_c03(self):
        self.output("""
change(n) {
    if n == 0 { return none }
    if n == 1 { return err("bad") }
    return n * 3
}
target = 41
for i in 0..2 {
    match target = change(i) {
        ok(_) => print(target)
        none => print(target)
        err(_) => print(target)
    }
}
""", "41\n41\n6\n")

    def test_c03_panic_consumes_target(self):
        for access in [
            "match x = fail() { panic(_) => print(x) }",
            "match x = fail() { panic(_) => {} }\nprint(x)",
            "if true { match x = fail() { panic(_) => {} } }\nprint(x)",
            "for i in 0..2 { print(x)\nmatch x = fail() { panic(_) => {} } }",
        ]:
            self.reject('fail() { panic("broken") }\nx = 4\n' + access, "moved")
        self.output("""
fail() { panic("broken") }
x = 4
match x = fail() { panic(_) => x = 10 }
print(x)
""", "10\n")
        self.output("""
a = [1, 2]
for x in a { match x = 14 { ok(_) => print(x) } }
print(a)
""", "14\n14\n[14, 14]\n")

    def test_branch_ownership(self):
        self.output("""
run(bool use) {
    a = [1, 2]
    b = a
    if use { b.append(3); print(b) } else { print(a) }
}
run(true)
run(false)
""", "[1, 2, 3]\n[1, 2]\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_move_unique_packed:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        (self.work / "main").unlink(missing_ok=True)
        for body in [
            "for item in b { item++ }",
            "if true { b[1] = 8 }",
            "c = b\nc.reverse()",
            "match b.pop() { panic(_) => {} }",
        ]:
            self.reject(f"a = [1, 2]\nb = a\n{body}\nprint(a)", "moved")
        self.reject("a = [1]\nb = [2]\nif true { b = a } else { b = [3] }\nb[0] = 3\nprint(a)", "moved")
        self.output("a = [1]\nb = a\nb.append(2)\na = [3]\nprint(a, b)", "[3] [1, 2]\n")
        self.reject("a = [1]\na[a.pop()] = 0", "borrowed")

    def test_branch_owner_selection_after_fallible_condition(self):
        self.output("""noinline pick(int n) heap(96) {
    a=[10,20]
    b=a
    if 10/n>0 {
        b[0]+=n
        return b
    } else {
        a[1]-=n
        return a
    }
}
for n in [0,1,-1,0,2,-2] {
    match pick(n) {
        ok(v)=>print(v)
        panic(e)=>print(e)
        err(e)=>print(e)
    }
}
""", "DivisionByZero\n[11, 20]\n[10, 21]\nDivisionByZero\n[12, 20]\n[10, 22]\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_move_unique_packed:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.assertNotIn(b"\nrt_retain_reference:", listing)

    def test_lifetimes_across_edges(self):
        self.output("""
churn() heap(128) {
    for i in 1..500 {
        if [1, 2].len() == 2 { continue }
    }
    for j in 1..500 {
        match [1, 2][5] { panic(_) => assert [3, 4].len() == 2 }
    }
    return [1, 2]
}
print(churn())
""", "[1, 2]\n")
        self.output("""
arg(list(int) a, int x) { return a }
values = [1, 2]
print(values, values.pop())
for i in 1..400 {
    match arg([i], [1, 2][3]) { panic(_) => continue }
}
print(values)
""", "[1, 2] 2\n[1]\n")
        self.output("""
say(int n) {
    if n == 0 { return err("reason" + "!") }
    return "value" + "!"
}
for i in 0..4 {
    s = match say(i) { ok(v) => v err(e) => e }
    print(s)
}
""", "reason!\n" + "value!\n" * 4)

    def test_recursive_return_join(self):
        self.output("""
f(int n) {
    if n == 0 { return 1 }
    if n == 1 { return f(n - 1) }
    return 0.5
}
g(int n) {
    if n == 0 { return 2 }
    if n == 1 { return h(n - 1) }
    return 1.5
}
h(int n) { return g(n) }
print(f(1), f(2), g(1), h(2))
""", "1.0 0.5 2.0 1.5\n")

    def test_c11(self):
        for op in ["a.append(i)", "a.pop()", "a.extend([1])", "a = [1]", "a.reverse()"]:
            self.reject(f"a = [1, 2]\nfor i in a {{ {op} }}", "borrowed")
        self.output("a = [1, 2, 3]\nfor x in a { x *= 3 }\nprint(a)", "[3, 6, 9]\n")

    def test_c16_no_false_proof(self):
        self.source("print(1)")
        for option in ["--verified", "--evidence"]:
            self.command("build", option, status=1)
            self.assertFalse((self.work / "main").exists())
        self.command("verify", "main", status=1)

    def test_lexical_boundaries(self):
        self.output("a = 1 /* nested /* */\n end */ b = 2\r\nprint(\n a +\n b,\n)", "3\n")
        self.output('print("ab"\n .upper())\nprint(1 +\n 2)\nprint(3); print(4)', "AB\n3\n3\n4\n")
        self.output("print(0b1_011, 0o11, 0xFF, 4_000, 3e-1, 1.5e+2)", "11 9 255 4000 0.3 150.0\n")
        self.output("x = 1\nif false { x = 9 }\nelse if true { x = 2 }\nprint(x)", "2\n")

    def test_bytes_and_interpolation(self):
        self.output(r'''print("\u{1F9EA}\n\x41\0", '\x41', 'é', '\'')''', "🧪\nA\0 65 233 39\n")
        self.output('print("""one\ntwo""")', "one\ntwo\n")
        self.output('x = 2\nprint(f"{{{x + 1}}} {f"{x * x}!"} {"//"}")', "{3} 4! //\n")
        self.output('print(f"""Hi\n{3 + 4}""")', "Hi\n7\n")

    def test_invalid_input(self):
        for text, reason in [
            (b"print(\xff)", "invalid UTF-8"), (b"\xc0\x80", "invalid UTF-8"),
            (b"\xf4\x90\x80\x80", "invalid UTF-8"), (b"\xed\xa0\x80", "invalid UTF-8"),
            (b"\xf0\x80\x80\x80", "invalid UTF-8"), (b"abc\x00", "NUL"),
            (b"\r", "LF or CRLF"), ("x = 012_", "digit"), ("x = 0x", "digit"),
            ("x = 0b2", "digit"), ("x = 1e+", "digit"), ("x = 1__0", "digit"),
            ("/* /**/", "unterminated"), ('s = "unfinished', "unterminated"),
            ("a = 'xx'", "one byte"), (r's = "\u{d800}"', "scalar"),
            (r's = "\u{110000}"', "scalar"), (r's = "\x0"', "hexadecimal"),
            (r's = "\xGG"', "hexadecimal"), (r's = "\q"', "escape"),
            ('s = f"}"', "literal brace"), ("x = 1 y = 2", "between statements"),
            ("a___b = 1", "reserved"), ("a_ = 1", "reserved"),
            ("x = 1\nprint(x", "expected"), ("if true {", "unclosed"),
            ("if 1 {}", "bool"), ("foo() {", "unclosed"), ("print(1 2)", "expected"),
            ("x = 0\nx = x++ + 1", "between statements"),
        ]:
            with self.subTest(text=text):
                self.reject(text, reason)

    def test_scalar_column(self):
        self.reject('print("é") @', ":1:12:")

    def test_parameters(self):
        self.output("""
see(n) { print(n, end=""); return n }
f(a, b = see(a + 1), c = see(b + 1)) { print(":", a, b, c) }
f(see(1))
f(c=see(5), a=see(4), b=see(2))
f(7, c=9)
""", "123: 1 2 3\n542: 4 2 5\n8: 7 8 9\n")
        for args, message in [("1, a=2", "twice"), ("", "missing"), ("1, 2, 3", "too many"),
                              ("z=1", "unknown argument"), ("a=1, 2", "positional")]:
            self.reject(f"f(a, b=2) {{ return a }}\nprint(f({args}))", message)
        self.reject("f(a=1,b) { return b }", "required parameter")
        self.reject("f(a,a) { return a }", "duplicate parameter")

    def test_specialization(self):
        self.output("""
twice(x) { return x + x }
print(twice(12), twice(1.5), twice("yo"))
""", "24 3.0 yoyo\n")
        self.assertEqual(self.command("lower").stdout.count(b"twice("), 3)
        self.output("int panic fact(int n) { if n < 2 { return 1 } return n * fact(n-1) }\nprint(fact(8))", "40320\n")
        self.output("""
even(int x) { if x == 0 { return true } return odd(x - 1) }
odd(int x) { if x == 0 { return false } return even(x - 1) }
print(even(22), odd(35))
""", "true true\n")

    def test_missing_returns(self):
        self.reject("f(bool flag) { if flag { return 1 } }", "missing return")
        self.reject("f(bool flag) { if flag { return 1 } return }", "missing value")
        self.reject("int f() {}", "missing return")
        self.reject("f() { return f() }", "unresolved")
        self.reject("main() {}\nprint(1)", "cannot mix")
        self.reject("return 1\nprint(2)", "unreachable")

    def test_immutable(self):
        self.reject("let x = 1\nx++", "immutable")
        self.reject("FIRST = 1\nFIRST = 2", "immutable")
        self.reject("let x = [1]\nx[0] = 2", "immutable")
        self.reject("let x = 1\nif true { mut x = 2 }", "redeclare")
        self.reject("a = [1]\nb = a\nb.append(2)\nprint(a)", "moved")
        self.output("a = [1]\nb = copy(a)\nb.append(2)\nprint(a,b)", "[1] [1, 2]\n")

    def test_control(self):
        self.output("""
mut sum = 0
for (mut i = 0; i < 12; i++) {
    if i == 4 { continue }
    if i == 6 { break }
    sum += i
}
while sum > 8 { sum-- }
print(sum)
for n in 2147483646..2147483647 { print(n) }
for n in 2..1 { panic("empty") }
""", "8\n2147483646\n2147483647\n")
        self.reject("break", "outside")
        self.reject("continue", "outside")
        self.reject("for (i=0; i<3) {}", "expected ';'")

    def test_typed_handlers(self):
        self.output(r"""
int panic(IntegerOverflow) safe(int a, int b) {
    return match floordiv(a, b) {
        ok(x) => x
        panic(DivisionByZero _) => 0
    }
}
print(safe(7, 0))
match safe(-2147483648, -1) {
    panic(IntegerOverflow e) => print(e)
}
match panic("DivisionByZero") {
    panic(DivisionByZero _) => print("wrong")
    panic(str e) => print("custom", e)
}
match utf8("\xff") {
    err(InvalidEncoding e) => print("encoding", e)
    err(e) => print("wrong", e)
}
""", "0\nIntegerOverflow\ncustom DivisionByZero\nencoding InvalidEncoding\n")
        self.reject("int err(InvalidEncoding) f() { return err(\"text\") }", "undeclared error type str")
        self.reject("int panic(DivisionByZero) f(int x) { return x + x }", "IntegerOverflow")
        self.reject("match 7 { panic(_) => {} panic(OutOfBounds e) => {} }", "duplicate")
        self.reject("int err(WriteFailed | WriteFailed) f() { return 0 }", "duplicate")
        self.fails("n = 0\nmatch 1 / n { panic(IntegerOverflow _) => {} }", "DivisionByZero")
        self.fails('match err("EmptySeparator") { err(EmptySeparator _) => {} }', "EmptySeparator", "err")
        self.output('void err(WriteFailed) f() { print("typed") }\nf()', "typed\n")

    def test_native_root_exit_word_and_legacy_tail_entry(self):
        self.source("""
int err panic main() {
    n = read_int(stdin) ?? 0
    print([n])
    return n
}
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_word_launch>", listing)
        self.assertNotIn(b"<rt_launch>", listing)
        for value, status in ((b"42\n", 42), (b"-1\n", 255), (b"", 0)):
            with self.subTest(value=value):
                response = self.command("run", stdin=value, status=status)
                self.assertEqual(response.stdout, b"["+ (value.strip() or b"0") +b"]\n")
        rejected = self.command("run", stdin=b"bad\n", status=1)
        self.assertIn(b"InvalidInteger", rejected.stderr)
        self.source("""
int err panic main() target(v3,default) {
    print([1])
    return 7 if cpu.here.page.size == 4096 else 9
}
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_processor_word_launch>", listing)
        self.assertEqual(self.command("run", status=7 if os.sysconf("SC_PAGESIZE") == 4096 else 9).stdout, b"[1]\n")
        self.source("""
code(str s) { print(s); return 42 }
int err panic main() { become code("x") }
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_launch>", listing)
        self.assertNotIn(b"<rt_word_launch>", listing)
        self.assertEqual(self.command("run", status=42).stdout, b"x\n")

    def test_stack_limits(self):
        self.output("""
int panic(RecursionLimitExceeded | IntegerOverflow) down(int n) recursion(3) {
    if n == 0 { return 0 }
    return down(n - 1)
}
int err(TooDeep) deep() recursion(2) { return deep() }
void err(TooLong) loop() { while true bound(1) {} }
int panic(StackOverflow) tiny() stack(1) { return 0 }
big() stack(256KiB) { return 3 }
outer() stack(256) { return big() }
print(down(2))
match down(3) { panic(e) => print(e) }
match deep() { err(e) => print(e) }
match loop() { err(e) => print(e) }
match tiny() { panic(e) => print(e) }
match outer() { panic(e) => print(e) }
print(big())
""", "0\nRecursionLimitExceeded\nTooDeep\nTooLong\nStackOverflow\nStackOverflow\n3\n")
        report = self.command("stack").stdout
        self.assertIn(b"depth limit 3", report)
        self.assertIn(b"recovery reserve", report)
        outer = re.search(rb"outer: frame (\d+) bytes, peak (\d+) bytes, runtime ceiling 256 bytes", report)
        self.assertIsNotNone(outer, report)
        self.assertLessEqual(int(outer[1]), 256)
        self.assertGreater(int(outer[2]), 256)
        # The native result packet reduces the old nested frame peak.
        self.output("big() stack(256KiB) { return 3 }\nouter() stack(432) { return big() }\nprint(outer())", "3\n")
        self.reject("f() stack(2) stack(4) {}", "duplicate stack")
        self.reject("int f() stack(0) { return 0 }", "panic")
        self.reject("f() recursion(-1) {}", "nonnegative")
        self.reject("f() stack(5000MiB) {}", "out of range")

    def test_small_process_stack(self):
        self.source("""
int panic loop(int n) { return loop(n + 1) }
match loop(1) { panic(e) => print(e) }
""")
        self.command("build")
        def constrain():
            resource.setrlimit(resource.RLIMIT_STACK, (65536, 65536))
        r = subprocess.run([self.work / "main"], capture_output=True, timeout=5, preexec_fn=constrain)
        self.assertEqual((r.returncode, r.stdout), (0, b"StackOverflow\n"))

    def test_output_failure(self):
        self.source('print("value")')
        self.command("build")
        read_fd, write_fd = os.pipe()
        os.close(read_fd)
        with os.fdopen(write_fd, "wb") as pipe:
            run = subprocess.run([self.work / "main"], stdout=pipe, stderr=subprocess.PIPE, timeout=5)
        self.assertEqual(run.returncode, 1)
        self.assertIn(b"WriteFailed", run.stderr)

    def test_recursion_limit(self):
        self.output("""
int panic recurse(int n) { return recurse(n + 1) }
match recurse(0) { panic(reason) => print(reason) }
print("still running")
""", "StackOverflow\nstill running\n")

    def test_c08(self):
        self.source("positives(list(int) xs) { return [x for x in xs if x > 0] }")
        report = self.command("bounds").stdout
        self.assertIn(b"at most xs.len() elements", report)
        self.assertIn(b"no constant maximum", report)
        self.assertIn(b"heap: unknown", report)

    def test_c09(self):
        self.reject("f(int n) heap(4096, static) { return [x for x in 0..n] }", "unknown heap bound")
        self.output("""
values(int n) heap(10KiB) { return [i for i in 1..n] }
small() heap(4096) { return values(2000) }
empty() heap(0) { return [1] }
zero(int x) heap(0, static) { return x }
match small() { ok(_) => print("wrong") err(e) => print(e) }
match empty() { err(e) => print(e) }
print(values(4), zero(42))
""", "OutOfMemory\nOutOfMemory\n[1, 2, 3, 4] 42\n")
        self.reject("f() heap(99999999999999999) { return 1 }", "out of range")
        self.reject("f() heap(5000000KiB) { return 1 }", "out of range")
        self.reject("f() heap(-1) { return 1 }", "nonnegative")

    def test_loop_budget(self):
        self.output("""
f(int n) {
    for i in 1..4 bound(n) { print(i, end="") }
}
match f(2) { panic(e) => print(e) }
f(4)
while false bound(0) { print("wrong") }
""", "12LoopBoundExceeded\n1234")
        for loop in ["for (;;) bound(7)", "while true bound(3)", "for i in 0..100 bound(10)"]:
            self.fails(f"{loop} {{ continue }}", "LoopBoundExceeded")

    def test_budget_accounting_after_error(self):
        self.output("""
child() heap(128) { return [3, 4] }
parent() heap(24) {
    first = child()
    match child() { err(e) => print(e, first) }
    return first
}
for i in 1..3 { print(parent()) }
""", "OutOfMemory [3, 4]\n[3, 4]\n" * 3)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_move_unique_packed:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.assertNotIn(b"\nrt_retain_reference:", listing)

    def test_range_and_slices(self):
        self.output("""
a = [2, 3, 4, 5, 6]
print(a[-1], a[-3:-1], a[-50:50], a[2:2], a[1:4])
print("hello"[1:4], "abc"[-999:999])
print([x * 2 for x in a if x > 3])
print([x if x % 2 == 0 else 0 for x in 0..4])
""", "6 [4, 5] [2, 3, 4, 5, 6] [] [3, 4, 5]\nell abc\n[8, 10, 12]\n[0, 0, 2, 0, 4]\n")
        for index in ["-6", "5", "k", "NEG", "k:2", ":k"]:
            self.fails(f"a = [2,3,4,5,6]\nk = -1\nNEG = -2\nprint(a[{index}])", "OutOfBounds")
        self.reject("a = [1]\nprint(a[-0])", "negative zero")
        for suffix in ("[::]", "[::0]", "[::1]", "[::2]", "[::-1]", "[1:2:3]", "[::k]"):
            for value in ('[1,2,3]', '"abc"', 'utf8("abc")', 'utf16("abc")'):
                with self.subTest(suffix=suffix, value=value):
                    self.reject(f"a = {value}\nk = 2\nprint(a{suffix})", "slice steps are not supported")
        self.reject("int values[4] = [1,2,3,4]\nprint(values[::2])", "slice steps are not supported")

    def test_sum_generator_streams_without_allocating(self):
        source = """
show(int value) { print(value); return value }
input() { print("source"); return [0, 1, 2, 3] }
squares(list(int) xs) heap(0, static) {
    return sum(show(x * x) for x in xs if x > 0)
}
ints(int low, int high) heap(0, static) {
    return sum((x for x in low..high if x >= 0))
}
print(squares(input()))
print(ints(-5, 3), ints(2, 1), ints(-5, -1))
pairs = [(1, 2), (3, 4), (5, 6)]
print(sum(x + y for x, y in pairs if x < 5))
print(sum(x for x in 1..3) + sum(x for x in 4..5))
"""
        expected = "source\n1\n4\n9\n14\n6 0 0\n10\n15\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("x < 5", "x <= 5"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, expected.replace("\n10\n", "\n21\n").encode())
        self.source(source.replace("sum(x + y", 'sum("not numeric"'))
        result = self.command("build", "-j4", status=1)
        self.assertIn(b"requires numeric values", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_sum_generator_range_boundaries_and_outcomes(self):
        self.output("""
wrap_value(int x) { return (wrap int8) x }
double_value(int x) { return (double) x }
print(sum(wrap_value(127) for x in 1..2))
print(sum(double_value(x) / 2.0 for x in 1..4))
print(sum(double_value(x) / 2.0 for x in 1..0))
uint64 low = 18446744073709551614
uint64 high = 18446744073709551615
print(sum(1 for x in low..high))
print(sum(x for x in -9223372036854775808..-9223372036854775808))
""", "-2\n5.0\n0.0\n2\n-9223372036854775808\n")
        self.output("""
item(int x) { print(x); return 100 }
match sum((int8) item(x) for x in 1..3) {
    ok(total) => print(total)
    panic(e) => print(e)
}
""", "1\n2\nIntegerOverflow\n")
        self.output("""
item(int x) {
    print(x)
    if x == 2 { return err("stop") }
    return x
}
match sum(item(x) for x in 1..3) {
    ok(total) => print(total)
    err(e) => print(e)
    panic(e) => print(e)
}
""", "1\n2\nstop\n")

    def test_list_materializes_generator_once_and_owns_elements(self):
        source = """
trace(int n) { print(n); return n }
source() { print("prepared"); return [0, 1, 2, 3] }
data = source()
values = list(trace(x * x) for x in data if x != 0)
values[0] = 99
data[1] = 8
print(values, data)
list(uint8) bytes = list((255 for x in 1..2))
print(bytes, list(x for x in 2..1), list(x for x in 0..2 if false))
pairs = [(1, 2), (3, 4)]
print(list(y for x, y in pairs if x < 2))
"""
        expected = "prepared\n1\n4\n9\n[99, 4, 9] [0, 8, 2, 3]\n[255, 255] [] []\n[2]\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("x < 2", "x < 4"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, expected.replace("[2]\n", "[2, 4]\n").encode())
        self.source(source.replace("255 for", "256 for"))
        result = self.command("build", "-j4", status=1)
        self.assertIn(b"does not fit uint8", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_list_generator_propagates_failure_and_preserves_the_heap_limit(self):
        self.output("""
materialize(int limit) heap(0) { return list(x for x in 1..limit) }
match materialize(0) { ok(items) => print(items) err(e) => print(e) }
match materialize(2) { ok(items) => print(items) err(e) => print(e) }
item(int x) {
    print(x)
    if x == 2 { return err("stop") }
    return x
}
data = [8]
match data = list(item(x) for x in 1..3) {
    ok(items) => print(items)
    err(e) => print(e, data)
}
""", "[]\nOutOfMemory\n1\n2\nstop [8]\n")
        self.reject(
            "tainted bool allowed = true\nint n = list(1 for x in 1..3 if allowed).len()",
            "tainted input")
        self.reject("print(list((x for x in 1..3), 6))", "list requires one generator expression")

    def test_for_generator_is_lazy_across_continue_break_and_discard(self):
        source = """
trace(int x) { print("yield", x); return x }
bound_value(int x) { print("bound", x); return x }
scan(int high) heap(0, static) {
    offset = 80
    for v in (trace(x) for x in bound_value(0)..bound_value(high) if x > 0) {
        if v == 2 { continue }
        if v == 4 { break }
        v += 10
        print("body", v, offset)
    }
}
scan(5)
scan(-1)
for _ in (trace(x) for x in 0..1) { print("discard") }
for x in (x for x in 1..1) { print("fresh", x) }
"""
        expected = ("bound 0\nbound 5\nyield 1\nbody 11 80\nyield 2\nyield 3\nbody 13 80\nyield 4\n"
                    "bound 0\nbound -1\nyield 0\ndiscard\nyield 1\ndiscard\nfresh 1\n")
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("offset = 80", "offset = 90"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, expected.replace(" 80", " 90").encode())
        self.source(source.replace('print("body", v, offset)', 'print(hidden)'))
        result = self.command("build", "-j4", status=1)
        self.assertIn(b"undefined name 'hidden'", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_for_generator_failure_and_return_do_not_resume_it(self):
        self.output("""
item(int x) {
    print("item", x)
    if x == 2 { return err("stop") }
    return x
}
scan(bool exit_early) {
    for v in (item(x) for x in 1..4) {
        if exit_early { return v }
        print("body", v)
    }
    return 0
}
print(scan(true))
match scan(false) { ok(v) => print(v) err(e) => print(e) }
""", "item 1\n1\nitem 1\nbody 1\nitem 2\nstop\n")
        self.output("""
xs = [1, 2, 3]
for value in (x for x in xs) {
    value += 2
    print(value)
}
xs.append(4)
print(xs)
""", "3\n4\n5\n[1, 2, 3, 4]\n")

    def test_for_generator_preserves_the_source_borrow_and_scope(self):
        for src, message in [
            ("xs = [1]\nfor v in (x for x in xs) { xs.append(v) }", "while borrowed for iteration"),
            ("for v in (inner for inner in 1..2) { print(inner) }", "undefined name 'inner'"),
            ("inner = 0\nfor v in (inner for inner in 1..2) { print(v) }", "cannot shadow 'inner'"),
            ("for v in (x for x in 1..2) { print(v) }\nprint(v)", "undefined name 'v'"),
            ("unroll(2) for v in (x for x in 1..2) { print(v) }", "loop directives on immediate generator iteration"),
            ("tainted bool ok = true\nfor v in (1 for x in 1..2 if ok) { int n = v; print(n) }", "tainted input"),
        ]:
            with self.subTest(src=src):
                self.reject(src, message)

    def test_for_generator_yields_strings_records_tuples_and_lists(self):
        self.output("""
dataclass P { str name; int x }
ps = [P("ana", 1), P("ben", -3), P("cy", 5)]
words = ["a", "bb", "ccc"]
for w in (s.upper() for s in words if s.len() > 1) { print(w) }
for p in (q for q in ps if q.x > 0) { print(p.name, p.x) }
for q in (P(f"{p.name}!", p.x * 2) for p in ps) {
    if q.x > 5 { break }
    print(q.name, q.x)
}
for name, row in ((p.name, [p.x, p.x]) for p in ps) { print(name, row) }
for row in (r for r in [[1], [2, 3]] if r.len() > 1) {
    row.append(9)
    print(row)
}
print([w for w in (s + "!" for s in words)], sum(w.len() for w in (s for s in words if s != "a")))
""", "BB\nCCC\nana 1\ncy 5\nana! 2\nben! -6\nana [1, 1]\nben [-3, -3]\ncy [5, 5]\n"
           "[2, 3, 9]\n[a!, bb!, ccc!] 5\n")
        linear = "linear(commit) struct Ticket { int seat }\ncommit(Ticket t) { seat = destruct t; print(seat) }\n"
        for source, message in [
            (linear + "for t in (Ticket(n) for n in 1..2) { commit(t) }",
             "a linear value from a generator that a loop consumes"),
            ('words = ["a"]\nfor w in (s for s in words) { w += "!" }', "operation requires a growable string"),
            ('words = ["a"]\nfor w in (s for s in words) { words.append(w) }', "while borrowed for iteration"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_dictionary_items_as_a_list_of_pairs(self):
        self.output("""
ages = {"ana": 30, "ben": 25}
print(ages.items(), ages.keys(), ages.values())
pairs = ages.items()
for name, age in pairs { print(name, age) }
ages["cy"] = 41
print(pairs.len(), ages.items().len(), ages.items().sorted(reverse = true))
""", "[(ana, 30), (ben, 25)] [ana, ben] [30, 25]\nana 30\nben 25\n2 3 [(cy, 41), (ben, 25), (ana, 30)]\n")
        self.output("""
make(int n) { return {"x": n, "y": n * 2} }
print(make(3).items(), {1: 2}.items(), make(1).items().len())
""", "[(x, 3), (y, 6)] [(1, 2)] 2\n")
        self.reject("s = {1, 2}\nprint(s.items())", "unknown method 'items' on set(int)")

    def test_for_generator_bounds_count_yields_not_source_items(self):
        source = """
cap(int n) { print("cap", n); return n }
item(int n) { print("item", n); return n }
void err(TooLong | WriteFailed) scan(int n, bool stop) heap(0, static) {
    for v in (item(y) for y in (x for x in 1..5 if x % 2 == 0) if y > 0) bound(cap(n)) {
        print("body", v)
        if stop { break }
        continue
    }
}
match scan(1, false) { ok(_) => print("wrong") err(e) => print(e) }
scan(1, true)
scan(2, false)
for v in (x for x in 1..3 if x < 0) bound(0) { print("wrong", v) }
"""
        expected = ("cap 1\nitem 2\nbody 2\nitem 4\nTooLong\ncap 1\nitem 2\nbody 2\n"
                    "cap 2\nitem 2\nbody 2\nitem 4\nbody 4\n")
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_for_generator_bound_panics_and_preserves_producer_failure(self):
        self.fails("for v in (x for x in 1..2) bound(0) { print(v) }", "LoopBoundExceeded")
        self.output("""
item(int n) { if n == 1 { return err("producer") }; return n }
scan() {
    for v in (item(x) for x in 1..3) bound(0) { print("wrong", v) }
}
match scan() { err(e) => print(e) }
""", "producer\n")
        self.reject("tainted int n = 1\nfor v in (x for x in 1..2) bound(n) { print(v) }", "tainted")

    def test_generator_chain_keeps_each_stage_lazy_without_allocating(self):
        source = """
read(int x) { print("read", x); return x }
middle(int x) { print("middle", x); return x + 10 }
last(int x) { print("last", x); return x }
chain(int top) heap(0, static) {
    value = sum(last(z) for z in (middle(y) for y in (read(x) for x in 1..top if x != 2) if y < 4))
    print("sum", value)
    for y in (middle(y) for y in (read(y) for y in 1..top) if y > 1) {
        print("loop", y)
        break
    }
}
chain(5)
chain(0)
print(list("item" for _ in (x for x in 1..3 if x != 2)))
"""
        expected = ("read 1\nmiddle 1\nlast 11\nread 3\nmiddle 3\nlast 13\nread 4\nread 5\nsum 24\n"
                    "read 1\nread 2\nmiddle 2\nloop 12\nsum 0\n[item, item]\n")
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("if y < 4", "if y < 3"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        changed = expected.replace("middle 3\nlast 13\n", "").replace("sum 24", "sum 11")
        self.assertEqual(self.command("run").stdout, changed.encode())
        self.source(source.replace("last(z)", "last(y)"))
        result = self.command("build", "-j4", status=1)
        self.assertIn(b"undefined name 'y'", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_generator_chain_preserves_early_outcomes_and_taint(self):
        self.output("""
read(int x) {
    print("read", x)
    if x == 2 { return err("stop") }
    return x
}
match sum(y for y in (read(x) for x in 1..3) if y > 9) {
    ok(v) => print(v)
    err(e) => print(e)
    panic(e) => print(e)
}
""", "read 1\nread 2\nstop\n")
        for source, message in [
            ("print(sum(a for a, b in (x for x in 1..3)))", "generator destructuring requires a yielded tuple"),
            ("tainted bool yes = true\nint n = sum(1 for y in (x for x in 1..3 if yes))", "tainted input"),
            ("xs = [1,2]\nfor z in (y for y in (x for x in xs)) { xs.append(z) }", "while borrowed for iteration"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_generator_loop_invariants_check_consumer_iterations(self):
        source = """
probe(int n) { print("probe", n); return n }
scan(int limit, int mode) {
    mut count = 0
    for v in (x for x in (probe(n) for n in 1..4) if x > 1)
        bound(3) invariant count <= limit
    {
        print("body", v)
        count++
        if mode == 1 { continue }
        if mode == 2 { break }
    }
    print(count)
}
scan(3, 1)
match scan(0, 0) { panic(e) => print(e) }
match scan(0, 1) { panic(e) => print(e) }
match scan(0, 2) { panic(e) => print(e) }
"""
        expected = ("probe 1\nprobe 2\nbody 2\nprobe 3\nbody 3\nprobe 4\nbody 4\n3\n"
                    + "probe 1\nprobe 2\nbody 2\nInvariantFailed\n" * 3)
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_generator_loop_invariant_precedes_first_pull(self):
        self.output("""
probe(int n) { print("unexpected pull"); return n }
scan(int min) {
    for v in (probe(n) for n in 1..3 if n > 6) invariant min > 0 {
        print(v)
    }
    print("done")
}
match scan(0) { panic(e) => print(e) }
scan(1)
""", "InvariantFailed\ndone\n")
        self.fails("for v in (n for n in 1..0) invariant false { print(v) }", "InvariantFailed")
        self.reject("for v in (n for n in 1..2) invariant v > 0 { print(v) }", "undefined name 'v'")

    def test_generator_tuple_bindings_are_lazy_and_independent(self):
        source = """
part(int n) { print("part", n); return n }
scan() heap(0, static) {
    for a, b in ((part(n), part(n + 10)) for n in 1..4 if n > 1) bound(2) {
        a += 1
        print("body", a, b)
        if a == 4 { break }
    }
    print(sum(a + b for a, b in ((n, n * 2) for n in 1..3) if a > 1))
    for _, b in ((part(n), n) for n in 1..1) { print(b) }
}
scan()
"""
        expected = "part 2\npart 12\nbody 3 12\npart 3\npart 13\nbody 4 13\n15\npart 1\n1\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_generator_tuple_bindings_preserve_source_and_failures(self):
        self.output("""
pair(int n) { return (n, n + 1) }
d = {1: 10, 2: 20}
print(sum(a + b for a, b in ((k, v) for k, v in d.items())))
for a, b in (pair(k) for k in d.keys()) { print(a, b) }
""", "33\n1 2\n2 3\n")
        self.output("""
part(int n) { if n == 2 { return err("producer") }; return n }
scan() { for a, _ in ((n, part(n)) for n in 1..3) { print(a) } }
match scan() { err(e) => print(e) }
""", "1\nproducer\n")
        for source, diagnostic in [
            ("for a, b, c in ((n, n) for n in 1..2) { print(a, b, c) }", "expected 2 loop variables"),
            ("for a, b in ((n, n) for n in 1..2) { print(n) }", "undefined name 'n'"),
            ("tainted bool ok = true\nfor a, b in ((1, 2) for n in 1..2 if ok) { int x = b; print(x) }",
             "tainted input"),
        ]:
            with self.subTest(source=source):
                self.reject(source, diagnostic)

    def test_generator_quantifiers_short_circuit_without_allocating(self):
        source = """
item(int n) { print("item", n); return n }
search() heap(0, static) {
    print(some v in (item(n) for n in 1..6 if n % 2 == 0): v == 4)
    print(every v in (y for y in (item(n) for n in 1..6) if y > 1): v < 4)
    print(some v in (item(n) for n in 1..2 if n > 2): v > 0)
    print(every v in (item(n) for n in 1..0): v < 0)
}
search()
"""
        expected = "item 2\nitem 4\ntrue\nitem 1\nitem 2\nitem 3\nitem 4\nfalse\nfalse\ntrue\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_generator_quantifiers_preserve_errors_taint_and_scope(self):
        self.output("""
item(int n) {
    if n == 2 { return err("producer") }
    return n
}
search(int key) { return some v in (item(n) for n in 1..3): v == key }
print(search(1))
match search(3) { ok(v) => print(v) err(e) => print(e) }
""", "true\nproducer\n")
        self.reject("print(some v in (n for n in 1..2): n == 1)", "undefined name 'n'")
        self.reject("tainted bool yes = true\nbool ok = every v in (n for n in 1..2 if yes): v > 0", "tainted input")
        self.reject("f(int n) requires every v in (k for k in 1..n): v > 0 { return n }\nprint(f(2))",
                    "a generator source in a contract quantifier")

    def test_comprehensions_with_several_for_clauses(self):
        self.output("""
dataclass P { int x; int y }
xs = [1, 2, 3]
grid = [[1, 2], [3, 4]]
print([x * y for x in xs for y in xs if y > x], [c for row in grid if row[0] > 1 for c in row if c % 2 == 0])
print([(a, b, c) for a in 1..12 for b in a..12 for c in b..12 if a * a + b * b == c * c])
print({f"{i}-{j}": i * j for i in 0..1 for j in 0..i}, {i + j for i in 0..2 for j in 0..2 if i != j})
print([P(x, y) for x in 0..1 for y in 0..1 if x != y], list(x * y for x in xs for y in xs if x < 3))
""", "[2, 3, 6] [4]\n[(3, 4, 5), (6, 8, 10)]\n{0-0: 0, 1-0: 0, 1-1: 1} {1, 2, 3}\n"
             "[P(x=0, y=1), P(x=1, y=0)] [1, 2, 3, 2, 4, 6]\n")
        self.output("""
xs = [1, 2, 3]
print(sum(x * y for x in xs for y in xs), sum(x * y for x in xs if x > 1 for y in 0..x if y != x))
print(sum(1.5 * x for x in xs for y in xs))
""", "36 11\n27.0\n")
        self.output("""
xs = [1, 2, 3]
for v in (x * y for x in xs for y in [10, 20] if y > x * 5) { print(v) }
n = 0
for a, b in ((x, y + z) for x in 1..3 for y in 1..2 for z in [100, 200]) {
    n += 1
    if b == 202 { continue }
    if a == 2 && b == 102 { break }
    print(a, b)
}
print(n)
for w in (a + b for a in ["x", "y"] for b in ["1", "2"]) { for c in [1, 2] { if c == 2 { break } }; print(w) }
""", "10\n20\n40\n60\n1 101\n1 201\n1 102\n2 101\n2 201\n7\nx1\nx2\ny1\ny2\n")
        self.output("""
scan(int n) {
    for p in (x * 10 + y for x in 1..2 for y in 1..2) bound(n) { print(p) }
}
scan(4)
match scan(3) { panic(e) => print(e) }
""", "11\n12\n21\n22\n11\n12\n21\nLoopBoundExceeded\n")
        self.output("""
count_pairs(int n) {
    mut seen = 0
    for p in ((a, b) for a in 1..n for b in a..n) invariant seen >= 0 { seen += 1 }
    return seen
}
limited(int n) {
    mut seen = 0
    for p in ((a, b) for a in 1..n for b in 1..n) invariant seen < 3 { seen += 1 }
    return seen
}
print(count_pairs(3), count_pairs(0), limited(1))
match limited(2) { panic(e) => print(e) ok(v) => print(v) }
""", "6 0 1\nInvariantFailed\n")

    def test_generator_chains_over_several_for_clauses(self):
        self.output("""
xs = [1, 2]
for v in (y + 1 for y in (a * b for a in xs for b in xs)) { print(v) }
print(sum(y for y in (a * b for a in xs for b in xs)))
print([y for y in (a + b for a in xs for b in xs) if y > 2])
ys = [1, 2, 3]
print(list(z * 10 for z in (y for y in (a * b for a in ys if a > 1 for b in ys if b != a) if y > 3)))
for w in (s.upper() for s in (p + q for p in ["a", "b"] for q in ["x", "y"])) bound(4) { print(w) }
n = 0
for v in (y for y in (a + b for a in 1..3 for b in 1..3)) {
    n += 1
    if v == 5 { break }
}
print(n, {k: k * k for k in (a - b for a in 1..3 for b in 1..a)})
""", "2\n3\n3\n5\n9\n[3, 3, 4]\n[60, 60]\nAX\nAY\nBX\nBY\n6 {0: 0, 1: 1, 2: 4}\n")

    def test_eager_comprehensions_consume_generators_in_order(self):
        source = """
item(int n) { print("item", n); return n }
xs = [x + 10 for x in (item(n) for n in 1..5 if n > 2) if x < 5]
ys = {x % 2 for x in (n for n in 1..5)}
zs = {x: x + 1 for x in (y for y in (n for n in 1..5) if y < 4) if x > 1}
print(xs, 0 in ys, 1 in ys, ys.len(), zs[2], zs[3], zs.len())
print([x for x in (n for n in 1..2 if n > 3)])
"""
        expected = "item 3\nitem 4\nitem 5\n[13, 14] true true 2 3 4 2\n[]\n"
        self.output(source, expected)
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_eager_comprehension_propagates_generator_failure(self):
        self.output("""
item(int n) {
    if n == 2 { return err("producer") }
    print("item", n)
    return n
}
collect() { return [x for x in (item(n) for n in 1..3) if x > 2] }
match collect() { ok(xs) => print(xs) err(e) => print(e) }
""", "item 1\nproducer\n")
        self.reject("print([a for a,b in (n for n in 1..2)])", "generator destructuring requires a yielded tuple")

    def test_unsupported_generator_uses_are_diagnosed(self):
        for source, message in [
            ("print((x for x in 1..3))", "a generator outside immediate consumption by sum, list or for"),
            ("print(sum((x for x in 1..3), split(2)))", "does not accept reduction options"),
            ("print(sum(x for x in 1..3 if x))", "condition requires bool"),
            ("print(sum(missing for x in 1..3))", "undefined name 'missing'"),
            ("tainted bool allowed = true\nint n = sum(1 for x in 1..3 if allowed)", "tainted input"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_random_slices(self):
        rng = random.Random(5463)
        for length in [0, 1, 2, 7, 17]:
            original = list(range(length))
            lines = [f"list(int) a = {original}"]
            expected = []
            for _ in range(60):
                lo, hi = [rng.choice([None, rng.randint(-40, 40)]) for _ in range(2)]
                expr = ":".join("" if x is None else str(x) for x in [lo, hi])
                lines.append(f"print(a[{expr}])")
                expected.append(str(original[lo:hi]))
            self.output("\n".join(lines), "\n".join(expected) + "\n")

    def test_lists(self):
        self.output("""
a = [3, 2, 1, 1]
a.sort()
a.append(9)
a.extend(a[:2])
a.reverse()
popped = a.pop()
print(a, popped, a.count(1), a.index(2), a.index(42) ?? -1)
print(2 in a, 100 not in a, a == copy(a))
a.extend(a)
print(a.len())
""", "[1, 1, 9, 3, 2, 1] 1 3 4 -1\ntrue true true\n12\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_slice>",listing)
        (self.work/"main").unlink(missing_ok=True)
        self.fails("list(int) a = []\nprint(a.pop())", "OutOfBounds")
        self.reject("a = []", "element type")
        self.reject("a = [1,2]\na.append(false)", "cannot convert")
        self.reject('a = 7\na[0] = 0', "only list")
        self.reject("a = [1]\na[0] = a.pop()", "borrowed")

    def test_strings(self):
        self.output("""
a = " a,b,,C ".strip().split(",")
print(a.len(), a[0].upper(), a[-1].lower(), a.join("/"))
print("a,b,c".split(",", 1).join("+"), "x,y".split(",", 0).len())
print("hello".startswith("he"), "hello".endswith("llo"), "hello".index("ll"))
print("hello".replace("l","!"), "baabaa".count("aa"))
print(" ab ".lstrip(), " ab ".rstrip(), sep="-", end="!")
""", "4 A c a/b//C\na+b,c 1\ntrue true 2\nhe!!o 2\nab - ab!")
        self.fails('print("a".split(""))', "EmptySeparator", "err")
        self.fails(r'print(utf8("\xfe"))', "InvalidEncoding", "err")
        self.fails('print(ascii("é"))', "InvalidEncoding", "err")
        self.output('print(utf8("é").len(), ascii("a"), str(123), sep="|")', "2|a|123\n")

    def test_readings(self):
        app = ROOT / "tests/examples/readings.q"
        r = self.command("run", app, stdin=b"2\n7\r\n -8 \r\n5000\n1.2\n3")
        self.assertEqual(r.stdout, b"outside sensor range\ninvalid number\n4 -8 7 1.0\n")
        r = self.command("run", app, stdin=b"191\n" * 10000)
        self.assertEqual(r.stdout, b"10000 191 191 191.0\n")
        r = self.command("run", app, stdin=b"9" * 129, status=1)
        self.assertIn(b"TooLong", r.stderr)

    def test_line_input(self):
        self.source("while true { line = read_line(stdin) ?? break; print(line.len(), line) }")
        for data in [b"", b"\n", b"abc\n\ndef", b"hello\r\n", b"\r\r\n", b"last\r",
                     b"a" * 4095 + b"\r\n" + b"b" * 140000, b"\xff\x00\x01\n", b"\rA\n"]:
            lines = data.replace(b"\r\n", b"\n").split(b"\n")
            if lines[-1] == b"":
                lines.pop()
            expected = b"".join(str(len(line)).encode() + b" " + line + b"\n" for line in lines)
            self.assertEqual(self.command("run", stdin=data).stdout, expected)
        self.source("print(read_line(stdin, max=0))")
        self.assertEqual(self.command("run", stdin=b"\r\n").stdout, b"\n")
        self.assertIn(b"TooLong", self.command("run", stdin=b"x", status=1).stderr)
        self.source('read() heap(0) { return read_line(stdin) }\nprint(read())')
        self.assertIn(b"OutOfMemory", self.command("run", stdin=b"x", status=1).stderr)
        self.reject("read_line(stdin, max=-1)", "nonnegative")
        self.reject("read_line()", "stdin")

    def test_untrusted_data(self):
        for expression in ["read_line(stdin)", "read_line(stdin).strip()", "read_line(stdin) + \"!\"",
                           "read_line(stdin)[:]", "str(read_line(stdin).len())", 'f"{read_line(stdin)}"',
                           "read_line(stdin).split(\",\").join(\",\")"]:
            self.reject(f"str s = {expression}", "tainted")
        self.reject("int n = (int) read_line(stdin).len()", "tainted")
        self.reject("f(str s) { print(s) }\nf(read_line(stdin))", "tainted")
        self.reject("while true bound(read_line(stdin).len()) {}", "tainted")
        self.reject("bool b = read_line(stdin) == \"ok\"", "tainted")
        self.reject('tainted ascii s = "é"', "not valid ascii")
        self.source('tainted str s = read_line(stdin)\nif s == "ok" { print("accepted") }')
        self.assertEqual(self.command("run", stdin=b"ok").stdout, b"accepted\n")
        self.source("tainted utf8 s = utf8(read_line(stdin))\nprint(s[1:])")
        self.assertIn(b"InvalidEncoding", self.command("run", stdin="é".encode(), status=1).stderr)

    def test_integer_parser(self):
        for width in [8, 16, 32, 64]:
            for signed in [True, False]:
                type_name = f"{'' if signed else 'u'}int{width}"
                low = -(2**(width - 1)) if signed else 0
                high = 2**(width - signed) - 1
                self.output(f'print({type_name}.parse("{low}"), {type_name}.parse("+{high}"))',
                            f"{low} {high}\n")
                for invalid in [str(low - 1), str(high + 1), "3.14", "1e2", "0xF", "+", "-", "", " 1", "２"]:
                    self.fails(f'print({type_name}.parse("{invalid}"))', "InvalidInteger", "err")
        self.output('print(int.parse("x321x"[1:-1]))', "321\n")

    def test_list_operations(self):
        self.output("""
a = [1, 2, 3]
a.insert(1, 5)
a.insert(-1, 6)
print(a, a.pop(-2), a.remove(0), a)
b = ["a", "b", "c"]
b.insert(0, b[2])
print(b.pop(2), b)
print(b.min(), b.max())
list(int) empty = []
print(empty.sum(), empty.min() ?? 77, empty.max() ?? 88)
print(a.min(), a.max(), a.sum(), [2.5, -5.0, 3.5].sum())
list(wrap int8) tiny = [100, 100]
print(tiny.sum())
""", "[1, 5, 2, 6, 3] 6 1 [5, 2, 3]\nb [c, a, c]\na c\n0 77 88\n2 5 10 1.0\n-56\n")
        self.fails("print([2147483647, 1].sum())", "IntegerOverflow")
        for expr in ["a.insert(2, 4)", "a.pop(-2)", "a.remove(1)"]:
            self.fails(f"a = [1]\n{expr}", "OutOfBounds")
        self.reject("[true, false].sum()", "cannot compute")
        self.reject("a = [1]\na.insert(0, a.pop())", "borrowed")
        self.reject("a = [1]\nfor i in a { a.remove(0) }", "borrowed")

    def test_copy_parameters(self):
        self.output("""
edit(copy list(int) xs) {
    xs[0] = 5
    return xs
}
a = [1, 2]
print(edit(a), a)
""", "[5, 2] [1, 2]\n")
        self.fails("f(copy str x) { return x }\ng() heap(0) { return f(\"hi\") }\ng()", "OutOfMemory", "err")

    def test_lines_and_membership(self):
        self.output(r'''
print("aaa" in "aa", "b" not in "abc", "é" in "hé", "" in "")
print("abc\r\n\r\nhello\n".lines().join(":"))
print("".lines().len(), "\r".lines().len(), "a\rb".lines().len())
print("a,b,c".split(",", maxsplit=1).join(":"))
print("bc" in "xabcx"[1:-1], 'a' in "cat")
''', "false false true true\nabc::hello\n0 1 2\na:b,c\ntrue true\n")

    def test_storage_and_failures(self):
        self.output("""
make(int n) {
    a = [str(i) for i in 1..n]
    a.reverse()
    return a[:]
}
fail(n) {
    msg = make(n).join("/")
    return err(copy(msg[2:]))
}
for i in 1..1000 {
    match fail(10) {
        err(e) => assert e == "/9/8/7/6/5/4/3/2/1"
    }
}
print(make(5).join("-"))
""", "5-4-3-2-1\n")

    def test_errors_and_coalescing(self):
        self.output("""
f(int i) {
    x = [5,6].index(i) ?? return -1
    return x
}
print(f(6), f(10), none ?? none ?? 7)
print(match [2,3].index(3) { ok(x) => x * 2 none => -1 })
""", "1 -1 7\n2\n")
        self.fails('x() { return err("original") }\nprint(x() ?? 123)', "original", "err")
        self.fails('y() { panic("unchanged") }\nprint(y() ?? 456)', "unchanged")
        self.fails("print([1].index(0))", "", "none")
        self.fails('assert false', "AssertionFailed")

    def test_wrapping_and_casts(self):
        self.output("""
wrap unsigned char x = 255
x++
wrap int8 y = -128
print(x, y - 1, (wrap uint8) 511, (int) -3.75)
print(1 << 4, -8 >> 1, 2 | 1, 9 & 3, 7 ^ 3, ~0)
print(1.0 / 0.0, 0.0 / 0.0, -0.0)
""", "0 127 255 -3\n16 -4 3 1 4 -1\ninf nan -0.0\n")
        self.output("uint64 x = 18446744073709551615\nprint(x, x % 3)", "18446744073709551615 0\n")
        for expression in ["2147483647 + 1", "-2147483648 - 1", "floordiv(-2147483648, -1)", "1 << 31"]:
            self.reject(f"print({expression})", "constant expression failed with IntegerOverflow")
        for expression in ["1 << 32", "1 >> -1", "0 << 50"]:
            self.reject(f"print({expression})", "constant expression failed with InvalidShift")
        for expression in ["(int8) 128", "(char) -1", "(int) (0.0 / 0.0)", "(int64) 1e200"]:
            self.reject(f"print({expression})", "constant expression failed with CastOutOfRange")

    def test_types(self):
        for text, reason in [
            ("short a = 70000", "does not fit"), ("char a = -1", "does not fit"),
            ("uint64 a = 18446744073709551616", "outside"),
            ("a = 9223372036854775808", "does not fit"),
            ("a = true + 1", "incompatible types"), ("x = 1\nx = true", "cannot convert"),
            ("x = 1\nwrap int y = x", "cast"), ("print(1 && true)", "bool"),
            ("int64 x = 10\nprint(x / 2)", "exact 64-bit"),
            ("print(9007199254740993 / 2)", "exact 64-bit"),
            ("print(1e99999)", "out of range"),
        ]:
            with self.subTest(text=text):
                self.reject(text, reason)

    def test_floor_reference(self):
        rng = random.Random(422)
        pairs = [(x, y) for x in [-2**31, -1, 0, 1, 2**31 - 1]
                 for y in [-2**31, -2, -1, 1, 2, 2**31 - 1]]
        pairs.extend((rng.randrange(-2**31, 2**31), rng.randrange(-2**31, 2**31) or 1)
                     for _ in range(500))
        pairs = [(x, y) for x, y in pairs if (x, y) != (-2**31, -1)]
        lines = ["sample(int a, int b) { print(floordiv(a, b), a % b) }"]
        lines.extend(f"sample({x}, {y})" for x, y in pairs)
        self.output("\n".join(lines), "".join(f"{x // y} {x % y}\n" for x, y in pairs))

    def test_floating_reference(self):
        rng = random.Random(19)
        values = [1.1, -1.2, 1e-320, 5e-324, -0.0, 1.7976931348623157e308]
        for _ in range(55):
            value, = struct.unpack("d", rng.randbytes(8))
            if math.isfinite(value):
                values.append(value)
        self.output("\n".join(f"print({x!r})" for x in values), "".join(f"{x!r}\n" for x in values))

    def test_imports(self):
        library = self.work / "helpers.q"
        library.write_text('answer(x) { return x + 1 }\n_hidden() { return false }')
        self.output('#import "helpers.q" as lib\n#import <stdio> as io\nio.print(lib.answer(41))', "42\n")
        self.output('#from "helpers.q" import answer\n#from <stdio> import print\nprint(answer(41))', "42\n")
        self.reject('#from "helpers.q" import _hidden', "no public")
        self.reject('#import "helpers.q" as lib\nlib._hidden()', "private")
        self.reject('#import "missing.q" as lib', "cannot resolve")
        library.write_text('#import "main.q" as app')
        self.reject('#import "helpers.q" as lib', "cyclic import")

    def test_isolated_tests(self):
        self.source("""
test "one" { assert 2 * 3 == 6 }
test "two" { assert false }
test "three" { assert true }
print("application")
""")
        result = self.command("test", status=1)
        self.assertEqual(result.stdout, b"PASS one\nFAIL two\nPASS three\n")
        self.assertIn(b"AssertionFailed", result.stderr)
        self.assertEqual(self.command("run").stdout, b"application\n")
        self.reject('test "invalid" { assert 42 }\nprint(1)', "bool")

    def test_artifact(self):
        self.source('print("built")\ntest "not-emitted" { print("private value") }')
        names = ["a file; $x", "another"]
        for name in names:
            self.command("build", "-o", name)
        first, second = [(self.work / name).read_bytes() for name in names]
        self.assertEqual(first, second)
        self.assertNotIn(b"private value", first)
        self.assertIn(b"unverified", first)
        self.assertEqual(first[:7], b"\x7fELF\x02\x01\x01")
        kind, machine = struct.unpack_from("<HH", first, 16)
        self.assertEqual((kind, machine), (3, 62))
        entry, headers = struct.unpack_from("<QQ", first, 24)
        size, count = struct.unpack_from("<HH", first, 54)
        found = False
        for i in range(count):
            tag, flags, offset, addr, _, length, _, align = struct.unpack_from("<IIQQQQQQ", first, headers + i * size)
            self.assertNotIn(tag, (2, 3))
            self.assertNotEqual(flags & 3, 3)
            if tag == 1:
                self.assertEqual(offset % align, addr % align)
                self.assertLessEqual(offset + length, len(first))
                found |= addr <= entry < addr + length and flags & 1
        self.assertTrue(found)
        result = subprocess.run([self.work / names[0]], capture_output=True, timeout=5, check=True)
        self.assertEqual(result.stdout, b"built\n")
        self.assertFalse(result.stderr)

    def test_cli(self):
        self.source("int main() { return 39 }")
        self.command("run", status=39)
        self.command("build")
        original = (self.work / "main").read_bytes()
        self.command("build", "-o", "main.q", status=1)
        self.assertEqual(self.path.read_text(), "int main() { return 39 }")
        self.source("x = 1")
        self.command("build", "-Werror", status=1)
        self.assertEqual(original, (self.work / "main").read_bytes())
        self.command("build", env=dict(os.environ, QSARCH="arm"), status=1)
        self.command("build", "--panic=abort", status=1)
        self.command("build", "--bogus", status=1)
        self.assertEqual(original, (self.work / "main").read_bytes())
        self.source("f() { return 1 }")
        self.command("check")
        self.command("build", status=1)

    def test_c14_proof_obligations(self):
        self.source("print(42)")
        self.command("build")
        old = (self.work / "main").read_bytes()
        self.source("prove assert floordiv(8, 2) == 4")
        failure = self.command("build", "--proof-budget", "1", status=1)
        self.assertIn(b"proof budget exhausted", failure.stderr)
        self.assertEqual((self.work / "main").read_bytes(), old)
        self.command("build", "--proof-budget", "100")
        self.output("""
int f(int n) prove requires n > 0 { return n }
int g() prove ensures result == 3 { return 3 }
prove assert 1 + 2 == 3 && 3 < 4
print(f(4), g())
""", "4 3\n")
        self.assertNotIn(b"panic", self.command("lower").stdout)

    def test_proof_rejections(self):
        self.reject("prove assert false", "proof-only clause is false")
        self.reject("f(int x) { prove assert x > 1 }", "unresolved proof-only")
        self.reject("f(x) prove requires x > 0 { return x }\nf(-1)", "proof-only clause is false")
        self.reject("f() prove ensures result == 4 { return 5 }", "proof-only clause is false")
        self.reject("prove assert 7 / 0 == 3.5", "constant expression failed with DivisionByZero")
        self.reject("main() prove requires true {}", "external entry")
        self.reject("f() requires print(4) {}", "pure expression")
        self.reject("f(list(int) a) requires a.pop() == 3 {}", "pure method")
        self.reject("f(int n) requires old(n) > 0 {}", "postcondition")
        self.reject("f(int n) ensures old(x) == 3 {}", "function parameter")

    def test_contracts(self):
        self.output("""
int panic clamp(int x, int low, int high)
    requires low <= high
    ensures result >= low && result <= high
{
    if x < low { return low }
    if x > high { return high }
    return x
}
inc(int x) ensures result == old(x) + 1 { x++; return x }
bad(int x) ensures result == old(x) { return x + 1 }
early(int n) ensures result > 7 { if n == 0 { return none } return n }
up(list(int) a)
    requires every x in a: x >= 0
    ensures result.len() == old(a).len() && result[0] > old(a)[0]
{
    for x in a { x++ }
    return a
}
match clamp(42, 10, 0) { panic(PreconditionFailed p) => print(p) }
match bad(2) { panic(PostconditionFailed p) => print(p) }
print(early(0) ?? -1, clamp(20, 0, 10), inc(3), up([1, 2, 3]))
""", "PreconditionFailed\nPostconditionFailed\n-1 10 4 [2, 3, 4]\n")

    def test_invariants(self):
        for header, step in [
            ("while i < 1", "continue"), ("for (; i < 1;)", "continue"),
            ("for k in 1..1", "continue"), ("for k in [4]", "break")
        ]:
            self.fails(f"i = 0\n{header} invariant i == 0 {{ i++; {step} }}", "InvariantFailed")
        self.fails("while false invariant false {}", "InvariantFailed")
        self.output("""
int panic count(int n) requires n >= 0 ensures result == n {
    mut i = 0
    while i < n invariant 0 <= i <= n { i++ }
    return i
}
print(count(9))
""", "9\n")

    def test_quantifiers(self):
        self.output("""
list(int) empty = []
print(some x in empty: x == 1, every y in empty: y > 0)
print(some x in 1..5: x == 4, every n in 1..4: n < 10)
print(some x in [1, 0]: 1 / x > 0, every y in [-1, 0]: 1 / y > 0)
""", "false true\ntrue true\ntrue false\n")

    def test_c15(self):
        for mode, ext in [("archive", "a"), ("shared", "so")]:
            with self.subTest(mode=mode):
                filename = f"libapi.{ext}"
                args = ["build", "--lib", mode, ROOT / "tests/abi/api.q", "-o", filename]
                self.command(*args)
                first = (self.work / filename).read_bytes()
                self.command(*args)
                self.assertEqual(first, (self.work / filename).read_bytes())
                subprocess.run(["cc", "-std=c17", "-pthread", "-O2", "-Wall", "-Wextra", "-Werror",
                                "-I.", ROOT / "tests/abi/host.c", f"./{filename}", "-o", "host"],
                               cwd=self.work, timeout=15, check=True)
                subprocess.run(["./host"], cwd=self.work, timeout=15, check=True)

    def test_export_requirements(self):
        for src, problem in [
            ("int panic twice(int x) { return x+x }", "must name"),
            ("int panic(IntegerOverflow) ratio(int a, int b) { return floordiv(a, b) }", "DivisionByZero"),
            ("twice(x) { return x + x }", "explicit signature"),
            ("int x() { return 2 }\nprint(x())", "top-level"),
            ("int main() { return 0 }", "main"),
            ("int panic(StackOverflow) recurse(int x) { return recurse(x) }", "unbounded"),
            ("int testme(str x) { return x.len() }", "unsupported C boundary type"),
            ("int case(int x) { return x }", "reserved C"),
            ("int a() { return 1 }\nint A() { return 2 }", "collision"),
        ]:
            with self.subTest(src=src):
                self.source(src)
                r = self.command("build", "--lib", "shared", "main.q", "-o", "libapi.so", status=1)
                self.assertIn(problem, r.stderr.decode())
                self.assertFalse((self.work / "libapi.h").exists())
                self.assertFalse((self.work / "libapi.so").exists())

    def test_formatter_preserves_grouping_at_comments(self):
        self.source("x=3 // value\n\n\nprint(x)\n\n// next group\n\nprint(4)\n\n// end\n")
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.path.read_text(), "x = 3 // value\n\nprint(x)\n\n// next group\n\nprint(4)\n\n// end\n")
        self.assertEqual(self.command("run").stdout, b"3\n4\n")

    def test_formatting(self):
        for source in [
            'x=7 // 2\nprint( "https://example.test/a" , x )\n',
            'x=1/* hello /* nested */ end */+2\nprint(x)\n',
            'print(f"{{ {1+2} }}")',
            'print("""multi\n  line\n""")',
            'f(x){if x< 0{return -x}else{return x}}\nprint(f(-3))',
            'a=[1, 2, 3]\nprint(a[: 2],a[-2:])',
            'print(3 - -2, - -2, 4 - +1)',
            'print(1/*\n*/+2)',
            'for(i=0;i<4;i++){print(i)}',
            'print(f"{f"{2+2}"}")',
            'print(3)\n// final',
        ]:
            with self.subTest(source=source):
                self.source(source)
                before = self.command("run")
                self.command("fmt")
                self.command("fmt", "--check")
                self.assertEqual(before.stdout, self.command("run").stdout)
        self.source('x=7 // 2\nprint( "https://example.test/a" , x )\n')
        self.command("fmt", "--check", status=1)
        self.command("fmt")
        self.assertEqual(self.path.read_text(), 'x = 7 // 2\nprint("https://example.test/a", x)\n')
        self.source("if true {")
        self.command("fmt", status=1)
        self.assertEqual(self.path.read_text(), "if true {")
