import subprocess

from example_runner import emulator
from support import CompilerCase


HIGHER_ORDER = """
apply_twice(f, x) {
    return f(f(x))
}

compose(f, g, x) {
    return g(f(x))
}

triple(int v) {
    return v * 3
}

print(apply_twice(triple, 5))
print(apply_twice((v) { return v + 1 }, 5))
print(compose(triple, (int v) { return v - 1 }, 4))
"""


class Lambdas(CompilerCase):
    def test_immediate_call_from_the_specification(self):
        self.output("""
x = (() {
  return 1
})()
print(x)
""", "1\n")

    def test_bound_and_named_function_values(self):
        self.output("""
twice(int v) { return v * 2 }
inc = (v) { return v + 1 }
typed = (int v, int step = 10) { return v + step }
g = twice
print(inc(4), g(4), typed(1), typed(1, step = 2))
""", "5 8 11 3\n")

    def test_higher_order_calls_specialize_per_callback(self):
        self.output(HIGHER_ORDER, "45\n7\n11\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("apply_twice(fn triple f, int x)", lowered)
        self.assertIn("apply_twice(lambda 15:19 f, int x)", lowered)
        self.assertIn("compose(fn triple f, lambda 16:23 g, int x)", lowered)

    def test_nested_returned_and_default_callbacks(self):
        self.output("""
adder() { return (v) { return v + 1 } }
run(f = (v) { return v * 2 }) { return f(21) }
outer = () {
    inner = (v) { return v * 2 }
    return inner(21)
}
dataclass Box {
    int n
    map(f) { return Box(f(this.n)) }
}
print(adder()(1), run(), run((v) { return v }), outer(), Box(1).map((v) { return v + 41 }).n)
""", "2 42 21 42 42\n")

    def test_generic_and_imported_functions_as_values(self):
        (self.work / "shapes.q").write_text("square(int v) { return v * v }\n")
        self.output("""
#from "shapes.q" import square
generic T
T ident(T v) { return v }
each(xs, f) {
    for x in xs { print(f(x)) }
}
g = ident
print(g(3), g("x"))
each([2, 3], square)
""", "3 x\n4\n9\n")

    def test_callback_effects_and_outcomes_reach_the_caller(self):
        self.output("""
safe(f, int x) {
    match f(x) {
        ok(v) => print(v)
        panic(r) => print("caught", r)
    }
}
safe((v) { return floordiv(10, v) }, 2)
safe((v) { return floordiv(10, v) }, 0)
each(xs, f) {
    for x in xs { f(x) }
}
each([1, 2], (v) { print(v * 10) })
""", "5\ncaught DivisionByZero\n10\n20\n")
        explicit = self.command("explicit", "--level", "3").stdout.decode()
        self.assertIn("each inferred effects(panic, io.write)", explicit)

    def test_function_values_keep_the_context_where_they_were_created(self):
        self.output("""
fixed() { return 4 }
call(f) { return f() }
outside = () { return rand() }
apply (rand = fixed) {
    print(call(outside) == 4 || call(outside) != 4)
    print(call(() { return rand() }))
    inside = () { return rand() % 6 + 1 }
    print(inside())
}
""", "true\n4\n5\n")
        lowered = self.command("lower").stdout.decode()
        self.assertEqual(lowered.count("int err lambda()"), 1)
        self.assertEqual(lowered.count("int lambda()"), 2)

    def test_control_flow_headers_stay_conditions(self):
        self.output("""
ready = true
x = 3
if (ready) { print("yes") }
while (x > 0) { x -= 1 }
match (x) {
    0 => print("zero")
    _ => print("other")
}
""", "yes\nzero\n")

    def test_formatting_round_trips(self):
        self.source(HIGHER_ORDER)
        self.command("fmt", "main.q")
        formatted = self.path.read_text()
        self.assertIn("apply_twice((v) {\n    return v + 1\n}, 5)", formatted)
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"45\n7\n11\n")

    def test_builds_are_deterministic(self):
        self.source(HIGHER_ORDER)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        self.path.write_text(HIGHER_ORDER.replace("v + 1", "v + 2"))
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(cached, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"45\n9\n11\n")

    def test_cross_targets(self):
        self.source(HIGHER_ORDER)
        for target in ("armv8.2-a", "rv64gc"):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator("aarch64" if target.startswith("arm") else "riscv64")
                if not qemu:
                    continue
                result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, b"45\n7\n11\n")

    def test_rejections(self):
        for source, message in [
            ("fact = (n) { return 1 if n <= 1 else n * fact(n - 1) }\nprint(fact(5))",
             "capturing an enclosing variable in a lambda"),
            ("f = (v) { return v + y }\nprint(f(1))", "undefined name 'y'"),
            ("g = (int x) { return x + y }\nprint(1)", "undefined name 'y'"),
            ("f = (v) { return v }\nprint(f)", "cannot print a function value"),
            ("f = (v) { return v }\nprint(f == f)", "function values cannot be compared"),
            ("a = (v) { return v }\nb = (v) { return v + 1 }\nf = a if true else b\nprint(f(1))",
             "choosing between function values at run time needs a declared function type"),
            ("g = () { return 1 }\napply (rand = () { return 2 }) {\n    g = () { return 2 }\n}\nprint(g())",
             "rebinding a function value to a different function"),
            ("print([1][0](2))", "cannot call a value of type int"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_a_lambda_cannot_outlive_the_apply_block_that_created_it(self):
        self.reject("""
make_counter() {
    apply (alloc = arena) {
        return () {
            v = [1, 2, 3]
            return v.len()
        }
    }
}
print(make_counter()())
""", "a function value cannot leave the apply block that created it")
        self.output("""
make() { return () { return [1, 2, 3] } }
apply (alloc = arena) {
    g = make()
    print(g().len())
}
""", "3\n")


CAPTURES = """
make_adder(k) {
    return (v) { return v + k }
}

count_above(list(int) xs, limit) {
    keep = (v) { return v > limit }
    total = 0
    for x in xs {
        if keep(x) { total += 1 }
    }
    return total
}

apply_twice(f, x) { return f(f(x)) }

add5 = make_adder(5)
print(add5(1), make_adder(10)(1), make_adder(1.5)(2.0))
print(count_above([1, 5, 9, 12], 4))
scale = 2.5
print(apply_twice((v) { return v * scale }, 2.0))
offset = 7
shifted = (v) { return add5(v) + offset }
print(apply_twice(shifted, 0))
"""


class Captures(CompilerCase):
    def test_captured_values_travel_with_the_function_value(self):
        self.output(CAPTURES, "6 11 3.5\n3\n12.5\n24\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("lambda(int v, int k)", lowered)
        self.assertIn("lambda(double v, double k)", lowered)
        self.assertIn("apply_twice(lambda 21:19 f, double x)", lowered)
        self.assertIn("lambda(int v, lambda 3:12 add5, int offset)", lowered)

    def test_nested_lambdas_defaults_and_contexts(self):
        self.output("""
a = 3
b = 4
outer = () {
    inner = (x) { return x * a + b }
    return inner(10)
}
v = 1
shadowed = (n) {
    g = (v) { return v * 2 }
    return g(n) + v
}
run(int k, f = (v) { return v + k }) { return f(1) }
fixed() { return 4 }
call(f) { return f() }
apply (rand = fixed) {
    base = 10
    print(call(() { return rand() + base }))
}
flag = false
print(outer(), shadowed(10), run(5), run(5, (v) { return v }), (() { return a if flag else b })())
""", "14\n34 21 6 1 4\n")

    def test_capture_happens_at_creation_and_keeps_checks(self):
        self.output("""
n = 1
n = 2
f = () { return n }
for x in [1, 2, 3] {
    g = (v) { return v + x }
    print(g(10))
}
print(f())
""", "11\n12\n13\n2\n")
        self.fails("""
big(int k) {
    h = (v) { return v + k }
    return h(1)
}
print(big(5))
print(big(2147483647))
""", "IntegerOverflow")

    def test_rejections(self):
        for source, message in [
            ("n = 1\nf = () { return n }\nn = 2\nprint(f())", "changing 'n' after a lambda captured it"),
            ("n = 1\nf = () { return n }\nn++\nprint(f())", "changing 'n' after a lambda captured it"),
            ("n = 0\nwhile n < 3 {\n    f = () { return n }\n    print(f())\n    n += 1\n}",
             "changing 'n' after a lambda captured it"),
            ("n = 0\nwhile n < 3 {\n    n += 1\n    f = () { return n }\n    print(f())\n}",
             "changing 'n' after a lambda captured it"),
            ("n = 1\nf = () {\n    n = 5\n    return n\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("n = 1\nf = () {\n    n += 1\n    return n\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("xs = [1, 2]\nf = () { return xs.len() }\nprint(f())", "capturing a list(int) variable in a lambda"),
            ("s = \"hi\"\nf = () { return s }\nprint(f())", "capturing a str variable in a lambda"),
            ("k = 3\nf = (v) { return v + k }\nprint(f(1, 2))", "too many arguments to 'lambda'"),
            ("k = 3\nf = (v) { return v + k }\nprint(f(1, k = 2))", "unknown argument 'k'"),
            ("make() {\n    apply (alloc = arena) {\n        k = 2\n        return (v) { return v * k }\n    }\n}\n"
             "print(make()(3))", "a function value cannot leave the apply block that created it"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_explicit_source_reads_captures_after_checking(self):
        self.source("k = 3\nf = (v) { return v + k }\nprint(f(1))\n")
        result = self.command("explicit", "main.q", "--level", "2")
        self.assertIn("rechecked explicit source", result.stderr.decode())
        self.assertIn("f = (v) { return v + k }", result.stdout.decode())

    def test_builds_are_deterministic(self):
        self.source(CAPTURES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        self.path.write_text(CAPTURES.replace("offset = 7", "offset = 8"))
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(cached, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"6 11 3.5\n3\n12.5\n26\n")

    def test_cross_targets(self):
        local = "k = 3\nf = (v) { return v + k }\nprint(f(1))\n"
        self.source(local)
        for target in ("armv8.2-a", "rv64gc"):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator("aarch64" if target.startswith("arm") else "riscv64")
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, b"4\n")
                self.source("call(f) { return f(1) }\nk = 3\nprint(call((v) { return v + k }))")
                result = self.command("build", "--target=" + target, status=1)
                self.assertIn("this argument type is unavailable", result.stderr.decode())
                self.source(local)


FUNCTION_TYPES = """
apply_twice(fn(int) -> int panic f, int x) {
    return f(f(x))
}

combine(fn(int, int) -> int op, int a, int b) {
    return op(a, b)
}

each(fn(int) -> void err visit, list(int) xs) {
    for x in xs {
        visit(x)
    }
}

first_small(fn(int) -> int? pick) {
    return pick(2) ?? -1
}

widen(fn(int) -> long f) {
    return f(7)
}

generic T = fn(int) -> int panic
both(T f, T g) {
    return f(1) + g(2)
}

twice(v) {
    return v * 2
}

generic N
N same(N v) {
    return v
}

run(fn(int) -> int panic f = (v) { return v * 2 }) {
    return f(21)
}

dataclass Counter {
    int n

    bump(fn(int) -> int panic step) {
        return step(n)
    }
}

k = 7
print(apply_twice((v) { return v + 1 }, 5), apply_twice(twice, 5), apply_twice((v) { return v + k }, 5))
print(combine((x, y) { return x * y }, 6, 7), widen((long v) { return v * 3 }), first_small((v) { return none if v > 1 else v }))
each((v) { print(v) }, [1, 2])
triple = (v) { return v * 3 }
print(both(triple, triple), run(), run(same), Counter(4).bump((v) { return v * 10 }))
print(combine((x, y, int scale = 10) { return x * scale + y }, 1, 2))
"""


class FunctionTypes(CompilerCase):
    def test_declared_function_types_accept_fitting_callables(self):
        self.output(FUNCTION_TYPES, "7 20 19\n42 21 -1\n1\n2\n9 42 21 40\n12\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("apply_twice(lambda 51:19 f, int x)", lowered)
        self.assertIn("apply_twice(fn twice f, int x)", lowered)
        self.assertIn("both(lambda 54:10 f, lambda 54:10 g)", lowered)
        self.assertIn("int64 lambda(int64 v)", lowered)

    def test_function_types_on_lambda_parameters(self):
        self.output("""
call = (fn(long) -> long f) { return f(2) }
print(call((x) { return x }))
identity(int x) { return x }
one = (fn(int) -> int f = identity) { return f(1) }
print(one())
""", "2\n1\n")
        self.assertIn(b"int64 lambda(int64 x)", self.command("lower").stdout)

    def test_inline_callback_defaults_on_lambda_parameters(self):
        source = """
pick = (int v, fn(int) -> int f = (x) {
    if x < 0 {
        return (1 + 2)
    }
    return x
}, fn(int) -> int g = (x) { return x }) {
    return g(f(v))
}
print(pick(-5), pick(8), pick(8, (x) { return 10 }))
"""
        self.output(source, "3 8 10\n")
        self.command("fmt", "main.q")
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"3 8 10\n")
        self.reject("""
wrong = (fn(int) -> int f = (x) { return 1.5 }) { return f(1) }
print(wrong())
""", "returns double but fn(int) -> int requires int")
        self.source(source)
        self.command("build", "--no-cache", "-j1")
        clean = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), clean)
        self.source(source.replace("1 + 2", "1 + 4"))
        self.assertEqual(self.command("run").stdout, b"5 8 10\n")

    def test_function_types_on_returned_lambdas_with_captures(self):
        source = """
make(int offset) {
    step = (int v) { return v + offset }
    return (fn(int) -> int panic callback) {
        return callback(step(offset))
    }
}
first = make(7)
second = make(8)
triple = (v) { return v * 3 }
print(first(triple), second(triple))
"""
        self.output(source, "42 48\n")
        self.command("fmt", "main.q")
        self.assertIn("fn(int) -> int panic callback", self.path.read_text())
        self.command("fmt", "--check", "main.q")
        self.command("build", "--no-cache", "-j1")
        image = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), image)
        self.command("build")
        self.assertEqual((self.work / "main").read_bytes(), image)
        self.source(source.replace("v * 3", "v + 3"))
        self.assertEqual(self.command("run").stdout, b"17 19\n")
        self.source(source + "\nunrelated() { return 2048 }\n")
        self.command("build")
        unrelated = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual((self.work / "main").read_bytes(), unrelated)
        self.source(source.replace("fn(int) -> int panic callback", "fn(int) -> double panic callback"))
        result = self.command("build", status=1)
        self.assertIn(b"returns int but fn(int) -> double panic requires double", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), unrelated)

    def test_function_types_on_lambdas_reject_incompatible_callbacks(self):
        for call, message in [
            ("g(1, 1)", "requires a function value, got int"),
            ("g((x) { return 1.5 }, 1)", "returns double but fn(int) -> int requires int"),
            ("g((x) { return x * x }, 2147483647)", "add 'panic' to its result"),
        ]:
            with self.subTest(call=call):
                self.reject(f"g = (fn(int) -> int f, int v) {{ return f(v) }}\nprint({call})", message)

    def test_calls_through_the_parameter_use_the_declared_types(self):
        self.output("""
run(fn(long) -> long f) {
    return f(1)
}
narrow(fn(double) -> double f) {
    return f(2)
}
print(run((v) { return v }), narrow((v) { return v / 4 }))
""", "1 0.5\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("int64 lambda(int64 v)", lowered)
        self.assertIn("double lambda(double v)", lowered)
        self.assertNotIn("lambda(int v)", lowered)

    def test_failure_alternatives_follow_the_declared_result(self):
        self.output("""
check(fn(int) -> int err f, int x) {
    return f(x)
}
positive = (v) {
    if v < 0 { err("negative") }
    return v
}
match check(positive, -1) {
    ok(v) => print(v)
    err(_) => print("failed")
}
print(check(positive, 2))
""", "failed\n2\n")
        self.reject("""
run(fn(int) -> int f, int x) {
    return f(x)
}
print(run((v) { return v * v }, 2147483647))
""", "the lambda at 5:11 can propagate an outcome that fn(int) -> int does not declare, add 'panic' to its result")
        self.output("""
run(fn(int) -> int panic f, int x) {
    return f(x)
}
match run((v) { return v * v }, 2147483647) {
    ok(v) => print(v)
    panic(_) => print("overflow")
}
""", "overflow\n")

    def test_a_bound_is_checked_even_when_the_parameter_is_unused(self):
        self.reject("""
keep(fn(int) -> double f) {
    return 1
}
print(keep((v) { return v * 2 }))
""", "the lambda at 5:12 returns int but fn(int) -> double requires double")

    def test_rejections(self):
        for source, message in [
            ("run(fn(int) -> int f) { return f(1) }\nprint(run(5))", "fn(int) -> int requires a function value, got int"),
            ("run(fn(int) -> int f) { return f(1) }\nprint(run((v) { return v * 1.5 }))",
             "the lambda at 2:11 returns double but fn(int) -> int requires int"),
            ("twice(fn(int) -> int panic f, int x) { return f(f(x)) }\nprint(twice((v) { return v * 1.5 }, 5))",
             "the lambda at 2:13 returns double but fn(int) -> int panic requires int"),
            ("run(fn(int) -> int f) { return f(1) }\nprint(run((a, b) { return a + b }))",
             "the lambda at 2:11 needs an argument for 'b' that fn(int) -> int does not pass"),
            ("run(fn(int) -> int f) { return f(1) }\nprint(run(() { return 1 }))",
             "the lambda at 2:11 takes 0 arguments but fn(int) -> int passes 1"),
            ("run(fn(int) -> int f) { return f(1) }\nprint(run((str s) { return 1 }))",
             "parameter 's' of the lambda at 2:11 takes str, but fn(int) -> int passes int"),
            ("run(fn(int) -> int f) { return f(1) }\nprint(run((v, step = 1) { return v + step }))",
             "an untyped default for 'step' beyond the arguments of fn(int) -> int"),
            ("run(fn(int) -> int f) { return f(1, 2) }\nprint(run((v) { return v }))",
             "a call through fn(int) -> int takes 1 argument, got 2"),
            ("run(fn(int) -> int f) { return f(v = 1) }\nprint(run((v) { return v }))",
             "a call through fn(int) -> int takes positional arguments"),
            ("run(fn(int) -> int f) { return f(1.5) }\nprint(run((v) { return v }))",
             "cannot convert double to int implicitly"),
            ("run(fn(str) -> str f) { return f(\"a\") }\nprint(run((s) { return s * 2 }))",
             "add 'err' to its result"),
            ("dataclass Box {\n    fn(int) -> int f\n}\nprint(1)",
             "a function type outside a parameter, local binding or list element"),
            ("fn(int) -> int make() { return (v) { return v } }\nprint(make()(1))",
             "a function type outside a parameter, local binding or list element"),
            ("run((int, fn(int) -> int) pair) { return 1 }\nprint(1)",
             "a function type outside a parameter, local binding or list element"),
            ("run(fn(fn(int) -> int) -> int f) { return 1 }\nprint(1)", "a function type inside a function type"),
            ("run(fn(int) -> fn(int) -> int f) { return 1 }\nprint(1)", "a function type inside a function type"),
            ("run(fn(int *) -> int f) { return 1 }\nprint(1)", "a pointer parameter in a function type"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_formatting_writes_the_arrow_with_spaces(self):
        self.source("run(fn(int,int)->int panic f) {\n    return f(1, 2)\n}\nprint(run((a, b) { return a + b }))\n")
        self.command("fmt", "main.q")
        formatted = self.path.read_text()
        self.assertIn("run(fn(int, int) -> int panic f) {", formatted)
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"3\n")

    def test_builds_are_deterministic_and_cached_builds_recheck_the_bound(self):
        self.source(FUNCTION_TYPES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        changed = FUNCTION_TYPES.replace("widen(fn(int) -> long f)", "widen(fn(int) -> int f)")
        self.path.write_text(changed)
        result = self.command("build", status=1)
        self.assertIn("returns int64 but fn(int) -> int requires int", result.stderr.decode())
        self.path.write_text(FUNCTION_TYPES.replace("v + k", "v + k + 1"))
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(cached, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"7 20 21\n42 21 -1\n1\n2\n9 42 21 40\n12\n")

    def test_cross_targets(self):
        self.source("""
apply_twice(fn(int) -> int panic f, int x) {
    return f(f(x))
}
triple(int v) { return v * 3 }
print(apply_twice(triple, 5), apply_twice((v) { return v + 1 }, 5))
""")
        for target in ("armv8.2-a", "rv64gc"):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator("aarch64" if target.startswith("arm") else "riscv64")
                if not qemu:
                    continue
                result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, b"45 7\n")


RUNTIME_VALUES = """
inc(int v) {
    return v + 1
}

double_it(int v) {
    return v * 2
}

pick(bool doubled, int x) {
    fn(int) -> int panic f = double_it if doubled else inc
    return f(x)
}

run_all(list(fn(int) -> int panic) stages, int start) {
    value = start
    for stage in stages {
        value = stage(value)
    }
    return value
}

apply_twice(fn(int) -> int panic f, int x) {
    return f(f(x))
}

call(g, x) {
    return g(x)
}

parse(str text) {
    return int.parse(text)
}

below(int limit, int v) {
    if v < limit {
        return v
    }
    return none
}

offset = 100
scale = 3
list(fn(int) -> int panic) stages = [inc, (v) { return v * scale }, double_it, (v) { return v - offset }]
print(pick(true, 5), pick(false, 5), run_all(stages, 4), stages.len())
print(stages[1](7), apply_twice(stages[0], 1), call(stages[3], 1))
fn(int) -> int panic shift = (v) { return v + offset }
print(apply_twice(shift, 1), call(shift, 2), run_all([shift, inc], 0))
fn(str) -> int err read = parse
fn(int) -> int? small = (v) { return below(10, v) }
print(read("42"), small(3) ?? -1, small(30) ?? -1)
fn(int) -> void err show = (v) { print("shown", v) }
show(9)
"""


class RunTimeFunctionValues(CompilerCase):
    def test_declared_function_types_choose_targets_at_run_time(self):
        self.output(RUNTIME_VALUES, "10 6 -70 4\n21 3 -99\n201 102 101\n42 3 -1\nshown 9\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("fn(int) -> int panic -> fn double_it, fn inc, lambda #1, lambda #2, lambda #3", lowered)
        self.assertIn("int panic fn inc(fn(int) -> int panic this, int $1)", lowered)
        self.assertIn("int panic lambda #1(fn(int) -> int panic this, int $1)", lowered)
        self.assertIn("fn(str) -> int err -> fn parse", lowered)
        self.assertIn("run_all(list(fn(int) -> int panic) stages, int start)", lowered)
        self.assertIn("apply_twice(fn(int) -> int panic f, int x)", lowered)

    def test_one_value_type_per_signature(self):
        self.output("""
twice(long v) { return v * 2 }
widen = (long v) { return v + 1 }
fn(int) -> long panic a = twice
fn(long) -> long panic b = twice
fn(int)->long panic c = widen
fn(long) -> long panic d = widen
total(list(fn(int) -> long panic) fs) {
    long t = 0
    for f in fs { t += f(10) }
    return t
}
list(fn(int)->long panic) xs = [a, c]
print(a(3), b(4), c(5), d(6), total(xs), total([twice, widen]))
""", "6 8 6 7 31 31\n")

    def test_captures_contexts_and_failures_follow_the_target(self):
        self.output("""
fixed() { return 4 }
call_it(fn() -> int panic g) { return g() }
for x in [1, 2, 3] {
    fn(int) -> int panic g = (v) { return v + x }
    print(g(10))
}
apply (rand = fixed) {
    base = 10
    fn() -> int panic h = () { return rand() + base }
    print(h(), call_it(h))
}
generic T
T ident(T v) { return v }
fn(int) -> int same = ident
fn(str) -> str text = ident
fn(int) -> int panic step = (v, int by = 2) { return v + by }
print(same(3), text("x"), step(1))
""", "11\n12\n13\n14 14\n3 x 3\n")
        self.fails("""
big(int v) { return v * 2147483647 }
keep(int v) { return v }
list(fn(int) -> int panic) fs = [keep, big]
for f in fs { print(f(1)) }
for f in fs { print(f(2)) }
""", "IntegerOverflow")
        self.fails("""
parse(str text) { return int.parse(text) }
fn(str) -> int err read = parse
print(read("12"))
print(read("zz") ?? -1)
""", "InvalidInteger", tag="err")

    def test_rejections(self):
        inc = "inc(int v) { return v + 1 }\n"
        for source, message in [
            ("fn(int) -> int f = (v) { return v * 1.5 }\nprint(f(1))",
             "the lambda at 1:20 returns double but fn(int) -> int requires int"),
            ("fn(int) -> int f = (a, b) { return a }\nprint(f(1))",
             "the lambda at 1:20 needs an argument for 'b' that fn(int) -> int does not pass"),
            ("fn(int) -> int f = 5\nprint(f(1))", "cannot borrow int as fn(int) -> int"),
            ("hello(int v) { print(v) }\nfn(int) -> void f = hello\nf(7)",
             "'hello' can propagate an outcome that fn(int) -> void does not declare, add 'err' to its result"),
            (inc + "fn(int) -> int panic f = inc\nprint(f(1, 2))", "a call through fn(int) -> int panic takes 1 argument, got 2"),
            (inc + "fn(int) -> int panic f = inc\nprint(f(v = 1))", "takes positional arguments"),
            (inc + "fn(int) -> int panic f = inc\nprint(f(1.5))", "cannot convert double to int implicitly"),
            (inc + "leak() {\n    fn(int) -> int panic g = inc\n    return g\n}\nprint(leak()(1))",
             "a function value of type fn(int) -> int panic borrows its captures, so call it or pass it as an argument"),
            (inc + "fn(int) -> int panic g = inc\nxs = [g]\nprint(xs.len())", "borrows its captures"),
            (inc + "fn(int) -> int panic g = inc\nprint(g)", "borrows its captures"),
            (inc + "mut fn(int) -> int panic g = inc\nprint(g(1))", "rebinding a variable with a declared function type"),
            (inc + "fn(int) -> int panic g = inc\ng = inc\nprint(g(1))", "cannot change immutable binding 'g'"),
            ("k = 1\nfn(int) -> int panic g = (v) { return v + k }\nk = 5\nprint(g(1))",
             "changing 'k' after a lambda captured it"),
            ("run(fn(int) -> int panic f) { return f(1) }\n" + inc + "fn(int) -> int err g = inc\nprint(run(g))",
             "fn(int) -> int err can propagate an outcome that fn(int) -> int panic does not declare"),
            ("run(fn(long) -> int f) { return f(1) }\nfn(int) -> int g = (v) { return v }\nprint(run(g))",
             "argument 1 of fn(int) -> int takes int, but fn(long) -> int passes int64"),
            ("run(fn(int, int) -> int f) { return f(1, 2) }\nfn(int) -> int g = (v) { return v }\nprint(run(g))",
             "fn(int) -> int takes 1 argument but fn(int, int) -> int passes 2"),
            ("run(fn(int) -> long f) { return f(1) }\nfn(int) -> int g = (v) { return v }\nprint(run(g))",
             "fn(int) -> int returns int but fn(int) -> long requires int64"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_formatting_round_trips(self):
        self.source("inc(int v) { return v + 1 }\nfn(int)->int panic f = inc\n"
                    "list(fn(int)->int panic) fs = [f, inc]\nprint(f(1), fs[1](2))\n")
        self.command("fmt", "main.q")
        formatted = self.path.read_text()
        self.assertIn("fn(int) -> int panic f = inc", formatted)
        self.assertIn("list(fn(int) -> int panic) fs = [f, inc]", formatted)
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"2 3\n")

    def test_explicit_source_names_the_run_time_choice(self):
        self.source(RUNTIME_VALUES)
        explicit = self.command("explicit", "main.q", "--level", "2").stdout.decode()
        self.assertIn("forms fn(int) -> int panic from fn double_it", explicit)
        self.assertIn("fn(int) -> int panic value selects its target at run time", explicit)

    def test_builds_are_deterministic_and_cached(self):
        self.source(RUNTIME_VALUES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        self.path.write_text(RUNTIME_VALUES.replace("v * scale", "v * scale + 1"))
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(cached, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout.split(b"\n")[1], b"22 3 -99")
        self.path.write_text(RUNTIME_VALUES.replace("(v) { return v + offset }", "(v) { return v * 1.5 }"))
        result = self.command("build", status=1)
        self.assertIn("the lambda at 47:30 returns double but fn(int) -> int panic requires int", result.stderr.decode())

    def test_cross_targets_reject_the_indirect_call(self):
        for source in (
            "inc(int v) { return v + 1 }\nfn(int) -> int panic f = inc\nprint(f(1))\n",
            "inc(int v) { return v + 1 }\nlist(fn(int) -> int panic) fs = [inc]\nfor f in fs { print(f(1)) }\n",
        ):
            self.source(source)
            for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
                with self.subTest(source=source, target=target):
                    result = self.command("build", "--target=" + target, status=1)
                    self.assertIn(f"calling a fn(int) -> int panic value is unavailable on {arch}",
                                  result.stderr.decode())
