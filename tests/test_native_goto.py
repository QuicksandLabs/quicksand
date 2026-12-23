import json
import random

import test_linear
from support import CompilerCase
from test_native_abi import body


class SafeGoto(CompilerCase):
    def listing(self, name, *flags):
        return body(self.command("build", "--asm", *flags).stdout.decode(), name)

    def test_direct_named_labels_and_conditional_early_exit(self):
        self.output("""triangle(int n) {
    total = 0
again:
    if unlikely n < 1 { goto done }
    total += n
    n -= 1
    goto again
done:
    return total
}
goto start
print_it:
print(triangle(-1), triangle(1), triangle(1000))
goto stop
start:
goto print_it
stop:
print(9)
""", "0 1 500500\n9\n")
        code = self.listing("triangle")
        self.assertNotIn("jmp rcx", code)
        self.assertIn(b"direct goto", self.command("lower").stdout)

    def test_namespaces_and_formatting(self):
        self.output("""dataclass Page {
    int value
    goto(int pos) { return value + pos }
}
choose(int x) {goto[x,y][x]
x:return x+2
y:return x+4}
page = Page(3)
print(page.goto(2))
inline start() { return choose(1) }
print(choose(0), start())
""", "5\n2 5\n")
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertIn("goto [x, y][x]\n    x: return x + 2", self.path.read_text())
        self.assertEqual(self.command("run").stdout, b"5\n2 5\n")
        sql = "select kind, symbol, scope from bindings where name='x' order by kind"
        rows = json.loads(self.command("query", "--format=json", sql).stdout)
        self.assertEqual([row["kind"] for row in rows], ["label", "parameter"])
        self.assertNotEqual(rows[0]["symbol"], rows[1]["symbol"])
        self.assertEqual(rows[0]["scope"], rows[1]["scope"])

    def test_threaded_interpreter_multiple_back_edges_and_argument_evaluation(self):
        rng = random.Random(30303)
        lines = ["""interpret(list(int) program) {
    a = 7
    b = 5
    pc = 0
    goto [add, sub, exchange, rotate, halt][program[pc]]
add:
    a += b
    pc++
    goto [add, sub, exchange, rotate, halt][program[pc]]
sub:
    b -= a
    pc++
    goto [add, sub, exchange, rotate, halt][program[pc]]
exchange:
    a, b = b, a
    pc++
    goto [add, sub, exchange, rotate, halt][program[pc]]
rotate:
    b += 1
    pc++
    goto [add, sub, exchange, rotate, halt][program[pc]]
halt:
    return a, b, pc
}"""]
        expected = []
        for _ in range(60):
            program = [rng.randrange(4) for _ in range(rng.randrange(25))]
            a, b = 7, 5
            for op in program:
                if op == 0:
                    a += b
                elif op == 1:
                    b -= a
                elif op == 2:
                    a, b = b, a
                else:
                    b += 1
            expected.append(f"({a}, {b}, {len(program)})\n")
            lines.append(f"print(interpret({program + [4]}))")
        self.output("\n".join(lines), "".join(expected))
        code = self.listing("interpret", "--target=v1", "-j1")
        self.assertEqual(code.count("jmp rcx"), 5)
        self.assertEqual(code, self.listing("interpret", "--target=v1", "--no-cache", "-j4"))
        self.assertEqual(self.command("lower").stdout.count(b"indexed jump table"), 5)
        self.output("""event(int code) { print(code); return code }
go(int code) {
    goto [one, two][event(code)]
one:
    return 10
two:
    return 20
}
print(go(1))
""", "1\n20\n")

    def test_tiny_and_large_tables_with_all_checked_widths(self):
        rng = random.Random(881006)
        for count in (1, 2, 3, 7, 64, 127, 128, 129, 256, 367):
            labels = [f"item{j}" for j in range(count)]
            arms = "\n".join(f"{label}: return {j + 1234}" for j, label in enumerate(labels))
            values = [0, count - 1, *(rng.randrange(count) for _ in range(10))]
            ty = "int" if count < 250 else "uint64"
            source = f"choose({ty} x) {{ goto [{', '.join(labels)}][x]\n{arms}\n}}\n"
            source += "\n".join(f"print(choose({n}))" for n in values)
            with self.subTest(count=count):
                self.output(source, "".join(f"{n + 1234}\n" for n in values))
                self.assertIn("jmp rcx", self.listing("choose"))
        for bits in (8, 16, 32, 64):
            for unsigned in (False, True):
                ty = ("u" if unsigned else "") + f"int{bits}"
                minimum = 0 if unsigned else -(1 << (bits - 1))
                maximum = minimum + (1 << bits) - 1
                inputs = [minimum, 0, 1, 2, 3, maximum]
                want = ["1" if n == 0 else "2" if n == 1 else "OutOfBounds" for n in inputs]
                cases = "\n".join(f"run({n})" for n in inputs)
                with self.subTest(ty=ty):
                    self.output(f"""pick({ty} x) {{
    goto [a,b][x]
a:  return 1
b:  return 2
}}
run({ty} x) {{
    match pick(x) {{ ok(n) => print(n) panic(OutOfBounds e) => print(e) }}
}}
{cases}
""", "".join(s + "\n" for s in want))
                    code = self.listing("pick")
                    self.assertIn("cmp rax, 1", code)
                    self.assertIn("ja ", code)
                    self.assertIn("jmp rcx", code)

    def test_negative_literal_and_runtime_indices(self):
        for index, response in [("-1", 30), ("-2", 20), ("-3", 10), ("0", 10)]:
            with self.subTest(index=index):
                self.output(f"""goto [a, b, c][{index}]
a: print(10); goto done
b: print(20); goto done
c: print(30)
done:
""", f"{response}\n")
        self.reject("goto [x][-0]\nx: print(1)", "negative zero")
        self.fails("goto [out][-2]\nout: print(2)", "OutOfBounds")
        self.fails("INDEX = -1\ngoto [out][INDEX]\nout: print(2)", "OutOfBounds")
        self.fails("n = 0\ngoto [out][n-1]\nout: print(2)", "OutOfBounds")

    def test_proved_bounds_only_when_valid_on_every_incoming_path(self):
        code = """choose(int n) {
    if n >= 0 && n < 3 {
        goto [first, middle, last][n]
    }
    return 0
first: return 11
middle: return 22
last: return 33
}
print(choose(-1), choose(8), choose(0), choose(1), choose(2))
"""
        self.output(code, "0 0 11 22 33\n")
        self.assertIn("indexed jump table  proved OutOfBounds", self.command("lower").stdout.decode())
        explicit = self.command("explicit", "--level", "all").stdout
        self.assertEqual(explicit.count(b"eliminated check for OutOfBounds"), 1)
        self.assertIn(b"indexed jump table", explicit)
        self.assertNotIn("cmp rax, 2", self.listing("choose"))
        for expression in ("n += 1", "n = 4", "n = -1"):
            with self.subTest(expression=expression):
                self.fails(code.replace("goto", expression + "\n        goto"), "OutOfBounds")
                self.assertIn("cmp rax, 2", self.listing("choose"))
        self.fails("""select_op(int n) {
    if n < 0 || n > 2 { return 0 }
again:
    goto [a,b,c][n]
a: n++; goto again
b: n++; goto again
c: n++; goto again
}
print(select_op(0))
""", "OutOfBounds")
        self.assertIn("cmp rax, 2", self.listing("select_op"))

    def test_sparse_nullary_union_and_declared_order(self):
        self.output("""int64 union Op { Add() = -23; Sub() = 0; End() = 9223372036854775807 }
step(Op op, int value) {
    goto [add, sub, stop][op]
add: return value + 1
sub: return value - 1
stop: return value
}
print(step(Add(), 5), step(Sub(), 7), step(End(), 99))
""", "6 6 99\n")
        code = self.listing("step")
        self.assertIn("jmp rcx", code)
        self.assertIn("cmovae", code)
        self.assertRegex(code, r"<rt_fail_code(?:_only)?>")

    def test_nullary_union_shape_rejections(self):
        self.reject("union Mode { A(); B() }\ngoto [x][A()]\nx: print(1)", "one label per variant")
        self.reject("union Mode { A(int a); B() }\ngoto [x,y][A(2)]\nx: print(1)\ny: print(2)", "payloads")

    def test_bypassed_declarations_and_inaccessible_regions(self):
        sources = [
            ("goto missing", "unknown or inaccessible label"),
            ("f() { again: print(1) }\ngoto again", "unknown or inaccessible label"),
            ("start: print(1)\nstart: print(2)", "duplicate label"),
            ("start: if true { start: print(1) }", "cannot shadow label"),
            ("goto outside\nif true { outside: print(1) }", "unknown or inaccessible label"),
            ("goto finish\nagain: goto again\nfinish: print(0)", "unreachable label"),
            ("goto x\na: goto b\nb: goto a\nx: print(3)", "unreachable label"),
            ("par for j in 1..4 { goto stop }\nstop: print(1)", "parallel kernel"),
            ("par for j in 1..4 { label: goto label }", "parallel kernel"),
            ("if true { goto end }\nx = 1\nend: print(x)", "crosses a variable declaration"),
            ("if true { goto [end][0] }\nx = 1\nend: print(x)", "crosses a variable declaration"),
            ("apply (alloc = arena) { goto end }\nend: print(1)", "handler or protected region"),
            ("thread.scope { goto end }\nend: print(1)", "handler or protected region"),
            ("precheck (true) { goto end }\nend: print(1)", "handler or protected region"),
            ("dispatch(v3, default) { goto end }\nend: print(1)", "handler or protected region"),
            ('match print(1) { err(_) => goto end }\nend: print(2)', "handler or protected region"),
            ("goto [a][true]\na: print(1)", "checked integer index"),
            ("goto [a][1.0]\na: print(1)", "checked integer index"),
            ("wrap int i = 0\ngoto [a][i]\na: print(1)", "checked integer index"),
            ("goto [][0]", "nonempty label table"),
            ("goto [one,two][1]\none: print(1)", "unknown or inaccessible label"),
            ("goto *addr", "expected"),
            ("goto\nend: print(1)", "requires a label"),
        ]
        for source, reason in sources:
            with self.subTest(source=source):
                self.reject(source, reason)

    def test_linear_cleanup_and_borrowed_origins(self):
        self.reject(test_linear.Linear.handle + """
if true {
    h = Handle(1)
    goto end
}
end: print(1)
""", "is not ended")
        self.reject(test_linear.Linear.handle + """
again:
h = Handle(2)
goto again
""", "is not ended")
        self.output(test_linear.Linear.handle + """
i = 0
again:
h = Handle(i)
close(h)
i += 1
if i < 10 { goto again }
print(i)
""", "10\n")
        self.output("""loop(int n) {
    xs = [0,0]
    i = 0
again:
    int t[2] = [i,i]
    if i < n {
        if i == 0 { xs = t }
        i += 1
        goto again
    }
    return xs[0] + t[0]
}
print(loop(88))
""", "88\n")

    def test_duplicate_targets_with_loop_exits_and_pin_scopes(self):
        self.output("""op(int code) {
    saved0 int total = 0
    for i in 1..8 {
        saved1 int x = i * i
        total += x
        if unlikely i == 3 {
            goto [positive,negative,negative,positive][code]
        }
    }
positive: return total
negative: return -total
}
print(op(0), op(1), op(2), op(3))
""", "14 -14 -14 14\n")
        self.reject("""op(int n) {
    saved1 int x = n
    if n > 0 { release x; goto stop }
stop:
    return x
}
print(op(2))
""", "consistently")

    def test_managed_values_changing_paths_and_bounded_work(self):
        self.output("""hold(int n) heap(4096) {
    log = ["start"]
    i = 0
again:
    history = ["x" * (i%16 + 1), str(i)]
    if i == n { goto stop }
    if i == 33 { log = history }
    i += 1
    goto again
stop:
    print(log[1], history[1])
}
hold(2000)
""", "33 2000\n")
        for branch in ("goto start", "goto [start, stop][0]"):
            with self.subTest(branch=branch):
                self.source(f"""run() {{
    apply (budget = Fuel(4)) {{
start:
        print(1)
        {branch}
stop:
        return
    }}
}}
match run() {{ err(OverBudget e) => print(e) }}
""".replace("stop:\n        return", "" if branch == "goto start" else "stop:\n        return"))
                self.assertEqual(self.command("run").stdout.decode(), "1\n1\nOverBudget\n")

    def test_loop_exit_checks_invariants_and_lexical_lifetimes(self):
        self.output("""escaped(int n) {
    x = 0
    while true {
        for i in 1..n {
            x += 1
            if x >= n { goto end }
        }
    }
end:
    return x
}
print(escaped(70))
""", "70\n")
        self.fails("""go() {
    i = 1
    while true invariant i > 0 {
        i = 0
        goto end
    }
end:
    return
}
go()
""", "InvariantFailed")

    def test_inline_unroll_direct_and_indexed_labels(self):
        self.output("""inline calculate(int a) {
    saved0 int result = 0
    goto [one,two][a % 2]
one: result = a + 1; goto done
two: result = a * 2
done: return result
}
sum(int n) {
    saved1 int total = 0
    align_loop(32) unroll(4) for i in 1..n {
        if unlikely i == 25 { goto end }
        if i % 5 == 0 { goto skip }
        total += calculate(i)
skip:
    }
end:
    return total
}
print(sum(80),sum(11))
""", "".join(str(sum(i + 1 if i % 2 == 0 else 2 * i for i in range(1, n) if i % 5)) + suffix
             for n, suffix in [(25, " "), (12, "\n")]))
        self.assertGreaterEqual(self.listing("sum").count("jmp rcx"), 4)

    def test_coverage_query_references_and_repeatable_machine_code(self):
        source = """choose(int n) {
    goto [one,two,three][n]
one: return 1
two: return 2
three: return 3
}
test "exercise" {
    assert choose(0) == 1
    assert choose(2) == 3
    assert choose(2) == 3
    match choose(7) { panic(OutOfBounds _) => {} }
}
print(choose(1))
"""
        self.source(source)
        report = json.loads(self.command("cover", "--format=json").stdout)["coverage"]
        self.assertEqual([item["hits"] for item in report if item["outcome"].startswith("index ")], [1, 0, 2])
        refs = "select name,line,kind from refs where name='two' order by line"
        expected = [{"name": "two", "line": 2, "kind": "reference"},
                    {"name": "two", "line": 4, "kind": "declaration"}]
        for flags in ((), ("--no-update",), ("--no-cache", "-j1")):
            self.assertEqual(json.loads(self.command("query", "--format=json", *flags, refs).stdout), expected)
        bindings = "select name from bindings where kind='label' order by line"
        declarations = json.loads(self.command("query", "--format=json", bindings).stdout)
        self.assertEqual(declarations, [{"name": label} for label in ("one", "two", "three")])
        a = self.listing("choose", "-j1")
        self.source(source.replace("choose(1)", "choose(0)"))
        self.assertEqual(self.command("run").stdout, b"1\n")
        self.assertEqual(self.listing("choose", "-j4"), a)
        self.assertEqual(self.command("run", "--no-cache").stdout, b"1\n")
