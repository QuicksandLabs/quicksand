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

    def test_uncalled_generic_functions_may_return_capturing_lambdas(self):
        self.source("""
make_callback(order) {
    return () { return order.total + 1 }
}
adder(k) {
    return (int x) { return x + k }
}
print(adder(2)(5))
""")
        result = self.command("run")
        self.assertEqual(result.stdout, b"7\n")
        self.assertIn(b"unused function 'make_callback'", result.stderr)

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

    def test_defaults_use_lexical_captures_and_earlier_parameters(self):
        source = """
make(int offset) {
    return (int x = offset, int y = x + offset) { return x, y }
}
a = make(8)
b = make(17)
offset = 100
print(a(), b(), a(5), b(y=12), a(7, y=6))
choose(str prefix) {
    return (str text = prefix) { return text }
}
print(choose("déjà")(), choose("déjà")("vu"))
maker(int offset) {
    return (f = (int x) { return x + offset }) { return f(4) }
}
print(maker(9)(), maker(4)((int x) { return x * 2 }))
"""
        expected = "(8, 16) (17, 34) (5, 13) (17, 12) (7, 6)\ndéjà vu\n13 8\n".encode()
        self.output(source, expected.decode())
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("make(17)", "make(21)"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, expected.replace(b"(17, 34)", b"(21, 42)").replace(b"(17, 12)", b"(21, 12)"))

    def test_captured_defaults_keep_call_site_order_outcomes_and_context(self):
        self.output("""
supply(int value) { print(value); return value }
fixed() { return 7 }
make(int base) {
    return (int x = supply(base), int y = supply(x + base), int z = supply(rand() + base)) {
        return x, y, z
    }
}
f = make(3)
apply (rand = fixed) {
    print(f(z=supply(20)))
    print(f(5))
    print(f(6, 7, 8))
}
call(fn(int) -> int panic g) { return g(3) }
amount = 10
print(call((int x, int by = amount) { return x + by }))
fn(int) -> int panic add = (int x, int by = amount) { return x + by }
print(add(5))
""", "20\n3\n6\n(3, 6, 20)\n8\n10\n(5, 8, 10)\n(6, 7, 8)\n13\n15\n")
        self.fails("""
make(int divisor) {
    return (int x = floordiv(10, divisor)) { return x }
}
f = make(0)
print(f(9))
print(f())
""", "DivisionByZero")
        self.reject('f = (int a = b, int b = 1) { return a }\nprint(f())', "undefined name 'b'")

    def test_scalar_captured_defaults_on_cross_targets(self):
        self.source("""
step = 7
f = (int x = step, int y = x + step) { return y }
print(f(), f(10), f(y=4))
""")
        for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
            with self.subTest(target=target):
                self.command("build", "--target=" + target, "--no-cache", "-j1")
                cold = (self.work / "main").read_bytes()
                self.command("build", "--target=" + target, "-j4")
                self.assertEqual((self.work / "main").read_bytes(), cold)
                qemu = emulator(arch)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"14 17 4\n", b""))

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
            ("s = \"a\"\nf = () {\n    s += \"b\"\n    return s\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("xs = [1]\nf = () { return xs.len() }\nxs = [1, 2]\nprint(f())", "changing 'xs' after a lambda captured it"),
            ("linear(fail=end) struct X { str name }\nend(X x) { _ = destruct x }\nx = X(\"a\")\n"
             "f = () { return x.name }\nprint(f())\nend(x)", "use of moved value 'x'"),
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
                self.command("build", "--target=" + target)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"4\n")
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

    def test_function_bounds_infer_literal_defaults(self):
        source = """
call(fn(int) -> int panic f, int x) { return f(x) }
flag(fn(int) -> bool f) { return f(0) }
word(fn(int) -> str f) { return f(1) }
apply_long(fn(int) -> long f) { return f(0) }
f = (v, step=2) { return v + step }
print(call(f, 5), f(5, 4))
print(flag((x, ok=true) { return ok }), word((x, label="hello") { return label }))
print(apply_long((x, n=-9223372036854775808) { return n }))
generic T
int bump(T x, T y=2) { return (int) x + (int) y }
call_small(fn(uint8) -> int panic g, uint8 p) { return g(p) }
print(call_small(bump, 10))
fn(int) -> int panic runtime_value = (v, step=3) { return v + step }
print(runtime_value(5))
"""
        expected = "7 9\ntrue hello\n-9223372036854775808\n12\n8\n"
        self.output(source, expected)
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("step=3", "step=8"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, expected.replace("\n8\n", "\n13\n").encode())
        self.source(source.replace("step=3", "step=1.5"))
        result = self.command("build", "-j4", status=1)
        self.assertIn(b"returns double", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_function_bounds_keep_literal_type_and_existing_rejections(self):
        for fallback, message in (
            ("1.25", "returns double"),
            ("none", "an untyped default for 'step'"),
            ("fallback()", "an untyped default for 'step'"),
        ):
            with self.subTest(fallback=fallback):
                source = "fallback() { return 1 }\ncall(fn(int) -> int panic g) { return g(0) }\n"
                self.reject(source + f"print(call((v, step={fallback}) {{ return step }}))", message)
        self.reject("""
generic T
int step(T x, T n=256) { return (int) n }
call(fn(uint8) -> int g, uint8 x) { return g(x) }
print(call(step, 0))
""", "literal does not fit uint8")

    def test_function_bounds_infer_defaults_from_bindings(self):
        source = """
call(fn(int) -> int f, int value) { return f(value) }
call_text(fn() -> utf16 f) { return f() }
make(int offset) {
    return (x, by=offset, again=by) { return again }
}
make_text(utf16 initial) {
    return (label=initial) { return label }
}
f = make(17)
offset = -1
print(call(f, 4), call((x, by=x) { return by }, 9), f(4, by=6))
print(call_text(make_text("😀")))
fn(int) -> int view = make(12)
print(view(8))
generic T
T first(T x, T y=x) { return y }
small(fn(uint8) -> uint8 g, uint8 x) { return g(x) }
print(small(first, 255))
"""
        expected = "17 9 6\n😀\n12\n255\n"
        self.output(source, expected)
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)
        self.source(source.replace("make(12)", "make(21)"))
        self.command("build", "-j4")
        warm = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j1")
        self.assertEqual((self.work / "main").read_bytes(), warm)
        self.assertEqual(self.command("run").stdout, expected.replace("\n12\n", "\n21\n").encode())
        self.source(source.replace("by=offset", "by=again"))
        result = self.command("build", "-j4", status=1)
        self.assertIn(b"an untyped default for 'by'", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), warm)

    def test_function_bound_checks_the_type_of_a_referenced_default(self):
        self.reject("""
call(fn(int) -> int f) { return f(0) }
make(double initial) { return (x, n=initial) { return n } }
print(call(make(1.5)))
""", "returns double")
        self.reject("""
generic T, U
int chosen(T x, U choice, T last=choice) { return (int) last }
call(fn(uint8, int) -> int f, uint8 x) { return f(x, 256) }
print(call(chosen, 0))
""", "generic 'T' requires the same type")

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

    def test_lambda_defaults_with_calls_groups_lists_and_indices(self):
        source = """
step(int n) {
    print(n)
    return n + 1
}
from_call = (int seed, int value = step(n = seed)) { return value }
grouped = (int x = (2 + 3)) { return x }
from_list = (values = [2, 4]) { return values[1] }
indexed = (int n = [6, 8][0]) { return n }
if (grouped() == 5) {
    print(grouped(), from_list(), from_list([8, 9]), indexed())
}
print(from_call(2), from_call(3), from_call(4, value = 10))
"""
        expected = b"5 4 9 6\n2\n3\n3 4 10\n"
        self.source(source)
        self.assertEqual(self.command("run", "--no-cache", "-j1").stdout, expected)
        self.command("fmt", "main.q")
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run", "-j4").stdout, expected)
        self.command("build", "--no-cache", "-j1")
        clean = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), clean)
        source = (self.work / "main.q").read_text()
        self.source(source.replace("[2, 4]", "[2, 7]"))
        self.assertEqual(self.command("run", "-j4").stdout, expected.replace(b"5 4", b"5 7"))
        previous = (self.work / "main").read_bytes()
        self.source("""
bad = (int n = (2 + 3), int required) { return n + required }
print(bad())
""")
        result = self.command("build", status=1)
        self.assertIn(b"required parameter after a default", result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), previous)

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
            ("run(fn(int) -> int f) { return f(1, 2) }\nprint(run((v) { return v }))",
             "a call through fn(int) -> int takes 1 argument, got 2"),
            ("run(fn(int) -> int f) { return f(v = 1) }\nprint(run((v) { return v }))",
             "a call through fn(int) -> int takes positional arguments"),
            ("run(fn(int) -> int f) { return f(1.5) }\nprint(run((v) { return v }))",
             "cannot convert double to int implicitly"),
            ("run(fn(str) -> str f) { return f(\"a\") }\nprint(run((s) { return s * 2 }))",
             "add 'err' to its result"),
            ("fn(int) -> int make(int k) { return (v) { return v * 1.5 + k } }\nprint(make(1)(1))",
             "the lambda at 1:37 returns double but fn(int) -> int requires int"),
            ("run(dict(str, fn(int) -> int) table) { return 1 }\nprint(1)",
             "a function type outside a parameter, result, local binding or list element"),
            ("run(fn(int) -> int * f) { return 1 }\nprint(1)", "a pointer result in a function type"),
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
            (inc + "mut list(fn(int) -> int panic) gs = [inc]\ngs.clear()",
             "this change to a list with a declared function type, use append, an index or a new list"),
            (inc + "fn(int) -> int panic g = inc\ng = inc\nprint(g(1))", "cannot change immutable binding 'g'"),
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

    def test_cross_targets_call_function_values(self):
        self.source("inc(int v) { return v + 1 }\nfn(int) -> int panic f = inc\nprint(f(1))\n")
        for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator(arch)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"2\n")
        self.source("inc(int v) { return v + 1 }\nlist(fn(int) -> int panic) fs = [inc]\nfor f in fs { print(f(1)) }\n")
        for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
            with self.subTest(target=target):
                result = self.command("build", "--target=" + target, status=1)
                self.assertIn(f"unavailable on {arch}", result.stderr.decode())


AGGREGATE_CAPTURES = """
dataclass Item {
    str name
    int qty
}

union Shape { Circle(int r); Square(int s) }

make_lookup(list(int) allowed) {
    return (v) { return v in allowed }
}

label(str prefix) {
    tag = (str s) { return prefix + ":" + s }
    return tag("x")
}

count(f, list(int) xs) {
    n = 0
    for x in xs {
        if f(x) {
            n += 1
        }
    }
    return n
}

limits = [2, 4, 8]
name = "box"
item = Item("pen", 3)
stock = {"pen": 3, "ink": 0}
seen = {"a"}
pair = (5, "five")
shape = Square(4)
grid = [[1, 2], [3]]
has = make_lookup(limits)
describe = (int i) { return name + " " + item.name + " " + str(limits[i] + item.qty) }
lookup = (str k) { return stock.get(k) ?? -1 }
size = () { return match shape { Circle(r) => r Square(s) => s * s } }
print(has(4), has(5), count(has, [1, 2, 3, 4]), label("p"))
print(describe(1), lookup("pen"), lookup("cap"), "a" in seen, (() { return "a" in seen })())
print(pair.1, (() { return pair.1 + "!" })(), size(), (() { return grid[1][0] + grid[0].len() })())
list(fn(int) -> bool panic) checks = [has, (v) { return v > limits[1] }]
print(checks[1](9), count(checks[0], [8, 9]))
"""


class AggregateCaptures(CompilerCase):
    def test_strings_lists_tables_and_records_are_captured(self):
        self.output(AGGREGATE_CAPTURES, "true false 2 p:x\nbox pen 7 3 -1 true true\nfive five! 16 5\ntrue 1\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("lambda(int v, list(int) allowed)", lowered)
        self.assertIn("lambda(str s, str prefix)", lowered)
        self.assertIn("lambda(str k, dict(str, int) stock)", lowered)

    def test_captures_keep_their_value_and_release_storage(self):
        self.source("""
long total = 0
for i in 0..200000 {
    xs = [i, i + 1, i + 2]
    s = "n" + str(i)
    d = {"k": i}
    f = (int k) { return xs[k] + s.len() + (d.get("k") ?? 0) }
    total += f(1)
}
print(total)
make() {
    ys = [4, 5]
    return (int i) { return ys[i] }
}
h = make()
print(h(1))
""")
        self.command("build")
        result = subprocess.run([self.work / "main"], capture_output=True, timeout=10)
        expected = sum(i + 1 + len("n" + str(i)) + i for i in range(200001))
        self.assertEqual(result.stdout, f"{expected}\n5\n".encode())

    def test_rejections(self):
        for source, message in [
            ("xs = [1, 2]\nf = () {\n    xs.append(3)\n    return xs.len()\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("xs = [1, 2]\nf = () {\n    xs[0] = 5\n    return xs[0]\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("s = \"ab\"\nf = () {\n    s += \"c\"\n    return s\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("d = {\"a\": 1}\nh = () { d[\"c\"] = 3 }\nh()", "assigning to a captured variable inside a lambda"),
            ("dataclass P {\n    int x\n    str s\n}\np = P(1, \"a\")\nf = () {\n    p.x = 3\n    return p.x\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
            ("xs = [1, 2]\nf = () { return xs.len() }\nxs.append(3)\nprint(f())", "changing 'xs' after a lambda captured it"),
            ("d = {\"a\": 1}\nh = () { return d.len() }\nd.clear()\nprint(h())", "changing 'd' after a lambda captured it"),
            ("dataclass P {\n    int x\n    str s\n}\np = P(1, \"a\")\nf = () { return p.x }\np.x = 4\nprint(f())",
             "changing 'p' after a lambda captured it"),
            ("make(list(int) xs) { return () { return xs.len() } }\nouter() {\n    apply (alloc = arena) {\n"
             "        ys = [7, 2, 3]\n        return make(ys)\n    }\n}\nprint(outer()())",
             "a function value cannot leave the apply block that created it"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(AGGREGATE_CAPTURES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        self.path.write_text(AGGREGATE_CAPTURES.replace('name = "box"', 'name = "crate"'))
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(cached, (self.work / "main").read_bytes())
        self.assertIn(b"crate pen 7", self.command("run").stdout)

    def test_cross_targets(self):
        self.source("name = \"ab\"\nf = () { return name.len() }\nprint(f())\n")
        for target in ("armv8.2-a", "rv64gc"):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator("aarch64" if target.startswith("arm") else "riscv64")
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"2\n")
                self.source("xs = [1]\nf = () { return xs.len() }\nprint(f())\n")
                self.command("build", "--target=" + target)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"1\n")
                self.source("d = {\"a\": 1}\nf = () { return d.len() }\nprint(f())\n")
                result = self.command("build", "--target=" + target, status=1)
                self.assertIn("this argument type is unavailable", result.stderr.decode())
                self.source("name = \"ab\"\nf = () { return name.len() }\nprint(f())\n")


CAPTURE_WRITES = """
each(list(int) xs, f) {
    for x in xs {
        f(x)
    }
}

counter() {
    count = 0
    inc = () { count += 1 }
    inc()
    inc()
    return count
}

hits = 0
seen = false
average = 0.0
note = (double v) {
    hits++
    seen = true
    average = (average * (hits - 1) + v) / hits
}
note(2.0)
note(4.0)
print(hits, seen, average, counter())
best = -1
each([3, 9, 2], (v) { if v > best { best = v } })
n = 1
show = () { return n }
double_it = () {
    twice = () { n *= 2 }
    twice()
    n += 1
}
double_it()
print(best, n, show())
n = 7
print(show())
for i in 0..2 {
    c = i
    bump = () { c += 100 }
    bump()
    print(c)
}
p = &n
read = () { return *p }
print(read())
"""


class CaptureWrites(CompilerCase):
    def test_assignments_update_the_captured_binding(self):
        self.output(CAPTURE_WRITES, "2 true 3.0 2\n9 3 3\n7\n100\n101\n102\n7\n")
        lowered = self.command("lower").stdout.decode()
        self.assertIn("lambda(double v, int * hits, bool * seen, double * average)", lowered)
        self.assertIn("lambda(int * n)", lowered)

    def test_checks_still_apply_through_the_capture(self):
        self.fails("n = 2147483647\nbump = () { n += 1 }\nbump()\nprint(n)", "IntegerOverflow")

    def test_rejections(self):
        for source, message in [
            ("make() {\n    c = 0\n    return () { c += 1 }\n}\nmake()()", "cannot return a pointer into local value 'c'"),
            ("make() {\n    c = 0\n    g = () { return c }\n    c = 5\n    return g\n}\nprint(make()())",
             "cannot return a pointer into local value 'c'"),
            ("xs = [1]\nf = () {\n    xs = [2]\n    return xs.len()\n}\nprint(f())",
             "assigning to a captured variable inside a lambda"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(CAPTURE_WRITES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])
        self.path.write_text(CAPTURE_WRITES.replace("n = 7", "n = 8"))
        self.command("build")
        cached = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(cached, (self.work / "main").read_bytes())
        self.assertIn(b"\n8\n", self.command("run").stdout)

    def test_cross_targets(self):
        self.source("n = 0\ninc = () { n += 1 }\ninc()\ninc()\nprint(n)\n")
        for target in ("armv8.2-a", "rv64gc"):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator("aarch64" if target.startswith("arm") else "riscv64")
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"2\n")


REBINDING = """
inc(int v) {
    return v + 1
}

double_it(int v) {
    return v * 2
}

last_step(int n) {
    mut fn(int) -> int panic f = inc
    for i in 0..n {
        if i % 2 == 1 {
            f = double_it
        } else {
            f = inc
        }
    }
    return f(10)
}

run(fn(int) -> int panic g) {
    return g(3)
}

mut fn(int) -> int panic f = inc
let before = run(f)
f = double_it
let middle = f(5)
let k = 10
f = (v) { return v + k }
print(before, middle, f(5), run(f))
print(last_step(0), last_step(1), last_step(2))
f = double_it if f(1) > 5 else inc
print(f(4))
mut fn() -> int panic later = () { return -1 }
for i in 0..3 {
    if i == 1 {
        later = () { return i * 100 }
    }
}
print(later())
"""


class RecordCaptureWrites(CompilerCase):
    def test_field_writes_update_the_captured_record(self):
        self.output("""
dataclass Pos { int x; int y }
dataclass Body { Pos at; double mass }
run_with(fn(int) -> void panic f, int n) { f(n) }
b = Body(Pos(1, 2), 3.0)
shift = (int d) {
    b.at.x += d
    b.mass = b.mass * 2.0
}
look = () { return b.at.x + b.at.y }
run_with(shift, 5)
shift(1)
b.at.y = 10
print(b.at.x, b.mass, look())
fn(int) -> void panic g = shift
g(2)
print(b.at.x)
c = Pos(0, 0)
reset = () { c = Pos(4, 4) }
copy = c
reset()
print(copy.x, c.x)
""", "7 12.0 17\n9\n0 4\n")
        self.assertIn("lambda(int d, Body * b)", self.command("lower").stdout.decode())

    def test_loops_and_later_replacement(self):
        self.output("""
dataclass Total { int n }
total = Total(0)
for i in 0..3 {
    add = (int v) { total.n += v }
    add(i)
}
bump = () { total.n += 1 }
total = Total(5)
bump()
print(total.n)
""", "6\n")

    def test_rejections(self):
        for source, message in [
            ("dataclass C { int n }\nlet c = C(0)\nlet inc = () { c.n += 1 }\ninc()", "cannot change immutable binding 'c'"),
            ("let k = 0\nlet inc = () { k += 1 }\ninc()", "cannot change immutable binding 'k'"),
            ("dataclass C { int n }\nmake() {\n    c = C(0)\n    return () { c.n += 1 }\n}\nmake()()",
             "cannot return a pointer into local value 'c'"),
            ("#from <sched> import Scheduler\ndataclass C { int n }\nmut c = C(0)\nlet inc = () { c.n += 1 }\n"
             "apply (sched = Scheduler(threads = 2)) {\n    let t = spawn inc()\n    await t\n}",
             "a borrowed pointer cannot escape to a worker"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


class FunctionRebinding(CompilerCase):
    def test_a_mut_binding_can_switch_function_values(self):
        self.output(REBINDING, "4 10 15 13\n11 20 11\n8\n100\n")

    def test_rejections(self):
        inc = "inc(int v) { return v + 1 }\n"
        for source, message in [
            ("mut fn() -> int panic f = () { return -1 }\nfor i in 0..3 {\n    let g = () { return i }\n"
             "    if i == 0 {\n        f = g\n    }\n}\nprint(f())",
             "'g' is declared again in each pass of the loop, so 'f' cannot keep borrowing it after the pass"),
            (inc + "mut fn(int) -> int panic f = inc\nf += 1", "a function value can only be replaced with '='"),
            (inc + "fn(int) -> int panic f = inc\nf = inc", "cannot change immutable binding 'f'"),
            (inc + "mut fn(int) -> int panic f = inc\nf = 3", "cannot borrow int as fn(int) -> int panic"),
            (inc + "mut fn(int) -> int f = inc\nf = (v) { return v * 1.5 }",
             "the lambda at 3:5 returns double but fn(int) -> int requires int"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(REBINDING)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


FUNCTION_RESULTS = """
inc(int v) {
    return v + 1
}

dbl(int v) {
    return v * 2
}

fn(int) -> int panic pick(bool c) {
    if c {
        return dbl
    }
    return inc
}

fn(int) -> int panic either(bool c) {
    return inc if c else ((v) { return v })
}

fn(int) -> int panic op(str name) {
    if name == "neg" {
        return (v) { return -v }
    }
    if name == "sq" {
        return (v) { return v * v }
    }
    return (v) { return v }
}

fn(int) -> int panic same(fn(int) -> int panic f) {
    return f
}

apply_twice(fn(int) -> int panic h, int x) {
    return h(h(x))
}

let fn(int) -> int panic f = pick(true)
print(f(5), pick(false)(5), either(true)(1), either(false)(1))
let list(fn(int) -> int panic) more = [op("neg"), op("sq"), same(inc)]
for g in more {
    print(g(7))
}
mut fn(int) -> int panic g = op("sq")
g = op("neg")
print(g(3), apply_twice(op("sq"), 3), same(dbl)(4))
"""


class FunctionResults(CompilerCase):
    def test_functions_return_function_values(self):
        self.output(FUNCTION_RESULTS, "10 6 2 1\n-7\n49\n8\n-3 81 8\n")

    def test_functions_return_bindings_of_functions_without_captures(self):
        self.output("""
inc(int v) { return v + 1 }
dbl(int v) { return v * 2 }
neg(int v) { return -v }
fn(int) -> int panic pick(str name) {
    mut fn(int) -> int panic f = inc
    if name == "dbl" {
        f = dbl
    } else if name == "neg" {
        f = neg
    }
    return f
}
fn(int) -> int panic plain() {
    let fn(int) -> int panic g = (v) { return v * 10 }
    return g
}
print(pick("dbl")(5), pick("neg")(5), pick("x")(5), plain()(2))
""", "10 -5 6 20\n")
        for source in (
            "fn(int) -> int panic make(int k) {\n    let fn(int) -> int panic g = (v) { return v + k }\n    return g\n}\n"
            "print(make(1)(1))",
            "inc(int v) { return v + 1 }\nfn(int) -> int panic make() {\n    mut c = 0\n"
            "    let fn(int) -> int panic g = (v) { return v + c }\n    c = 2\n    mut fn(int) -> int panic h = inc\n"
            "    h = g\n    return h\n}\nprint(make()(1))",
        ):
            with self.subTest(source=source):
                self.reject(source, "borrows its captures, so call it or pass it as an argument")

    def test_functions_return_lambdas_that_own_their_captures(self):
        self.output("""
fn(int) -> int panic adder(int k) {
    return (v) { return v + k }
}

fn() -> str err greet(str name) {
    let line = () { return "hi " + name }
    return line
}

fn(int) -> int panic same(fn(int) -> int panic f) {
    return f
}

fn(int) -> int panic shifted(int k) {
    return same(adder(k))
}

let g = greet("ed")
mut fn(int) -> int panic f = adder(0)
for i in 0..2 {
    f = adder(i * 10)
}
let base = 4
print(adder(1)(2), g(), greet("al")(), shifted(3)(1), f(1), same((v) { return v + base })(1))
""", "3 hi ed hi al 4 21 5\n")

    def test_rejections(self):
        inc = "inc(int v) { return v + 1 }\n"
        for source, message in [
            (inc + "fn(int) -> int panic make(int k) {\n    if k > 0 {\n        return (v) { return v + k }\n    }\n"
             "    return inc\n}\nprint(make(2)(1))",
             "a function that returns a lambda with captures must return that lambda on every path"),
            ("fn(int) -> int panic make(int k) {\n    if k > 0 {\n        return (v) { return v + k }\n    }\n"
             "    return (v) { return v - k }\n}\nprint(make(2)(1))",
             "a function that returns a lambda with captures must return that lambda on every path"),
            ("fn() -> int panic counter() {\n    mut n = 0\n    return () {\n        n += 1\n        return n\n    }\n}\n"
             "print(counter()())", "cannot return a pointer into local value 'n'"),
            ("fn(int) -> int panic make() { return 5 }\nprint(make()(1))", "cannot convert int to fn(int) -> int panic"),
            (inc + "fn(int) -> int make() { return inc }\nprint(make()(1))",
             "'inc' can propagate an outcome that fn(int) -> int does not declare, add 'panic' to its result"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_formatting_round_trips(self):
        self.source("inc(int v) { return v + 1 }\nfn(int)->int panic make() { return inc }\nprint(make()(1))\n")
        self.command("fmt", "main.q")
        self.assertIn("fn(int) -> int panic make() {", self.path.read_text())
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"2\n")

    def test_builds_are_deterministic(self):
        self.source(FUNCTION_RESULTS)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])

    def test_cross_targets_call_returned_function_values(self):
        self.source("inc(int v) { return v + 1 }\nfn(int) -> int panic make() { return inc }\nprint(make()(1))\n")
        for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator(arch)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, b"2\n")


WRITING_VALUES = """
run(fn() -> void panic f, int n) {
    for i in 0..n {
        f()
    }
}

inc_at(int *p) {
    let fn() -> void panic f = () { *p += 1 }
    f()
    f()
}

tally(int start) {
    mut n = start
    run(() { n += 1 }, 0)
    run(() { n *= 10 }, 1)
    return n
}

mut count = 0
let bump = () { count += 1 }
run(bump, 2)
let fn() -> void panic g = bump
g()
print(count)
mut total = 0
mut fn(int) -> void panic add = (v) { total += v }
add(5)
add = (v) { total += v * 10 }
add(2)
print(total)
let list(fn() -> void panic) steps = [() { count += 100 }, bump]
for s in steps {
    s()
}
mut x = 1
inc_at(&x)
mut offset = 1
let fn(int) -> int panic shift = (v) { return v + offset }
offset = 5
print(count, x, tally(4), shift(1))
"""


class WritingFunctionValues(CompilerCase):
    def test_function_types_accept_lambdas_that_change_captures(self):
        self.output(WRITING_VALUES, "4\n25\n105 3 500 6\n")

    def test_the_captured_binding_must_outlive_the_function_value(self):
        for source, message in [
            ("mut fn() -> void panic f = () { return }\nfor i in 0..2 {\n    mut c = i\n    f = () { c += 1 }\n}\nf()",
             "'c' is declared again in each pass of the loop, so 'f' cannot keep borrowing it after the pass"),
            ("mut fn() -> void panic f = () { return }\nif true {\n    mut c = 7\n    f = () { c += 1 }\n}\nf()",
             "'c' ends with its block while 'f' still borrows it"),
            ("mut fn() -> int panic f = () { return 0 }\nif true {\n    let k = 7\n    let g = () { return k }\n"
             "    f = g\n}\nprint(f())",
             "'g' ends with its block while 'f' still borrows it"),
            ("fn() -> void panic make() {\n    mut c = 0\n    return () { c += 1 }\n}\nmake()()",
             "cannot return a pointer into local value 'c'"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(WRITING_VALUES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


NESTED_TYPES = """
inc(int v) {
    return v + 1
}

dbl(int v) {
    return v * 2
}

apply_twice(fn(int) -> int panic g, int x) {
    return g(g(x))
}

run(fn(fn(int) -> int panic, int) -> int panic h, int x) {
    return h(inc, x) + h(dbl, x)
}

fn(int) -> int panic pick(bool c) {
    if c {
        return dbl
    }
    return inc
}

use(fn(bool) -> fn(int) -> int panic chooser) {
    return chooser(true)(10) + chooser(false)(10)
}

let k = 7
print(run(apply_twice, 3), run((g, x) { return g(x) * 100 }, 3), run((g, x) { return g(x + k) }, 1))
print(use(pick), use((c) { return inc }), use((c) { return (v) { return v - k } }))
let fn(bool) -> fn(int) -> int panic p = pick
let fn(int) -> int panic q = p(false)
let fn(fn(int) -> int panic, int) -> int panic h = (g, x) { return g(g(g(x))) }
let fn(bool) -> fn(int) -> int panic flip = (c) { return (v) { return -v } }
print(q(1), p(true)(4), h(dbl, 1), h(p(false), 1), flip(true)(3))
"""


class NestedFunctionTypes(CompilerCase):
    def test_function_types_take_and_return_function_values(self):
        self.output(NESTED_TYPES, "17 1000 25\n31 22 6\n2 8 8 4 -3\n")

    def test_rejections(self):
        use = "use(fn(bool) -> fn(int) -> int panic c) { return c(true)(1) }\n"
        for source, message in [
            (use + "print(use((b) { return 5 }))",
             "the lambda at 2:11 returns int but fn(bool) -> fn(int) -> int panic requires fn(int) -> int panic"),
            (use + "print(use((b) { return (v) { return v * 1.5 } }))",
             "the lambda at 2:24 returns double but fn(int) -> int panic requires int"),
            ("dbl(double v) { return v * 2 }\n" + use + "print(use((b) { return dbl }))",
             "'dbl' returns double but fn(int) -> int panic requires int"),
            ("let k = 2\nlet fn(bool) -> fn(int) -> int panic d = (b) { return (v) { return v + k } }\nprint(d(true)(4))",
             "returning or storing a function value that captures variables"),
            ("inc(int v) { return v + 1 }\nrun(fn(fn(int) -> int, int) -> int h) { return h(inc, 1) }\n"
             "print(run((g, x) { return g(x) }))",
             "'inc' can propagate an outcome that fn(int) -> int does not declare, add 'panic' to its result"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_formatting_round_trips(self):
        self.source("let fn(bool)->fn(int)->int panic c = (b) { return (v) { return v * 2 } }\nprint(c(true)(4))\n")
        self.command("fmt", "main.q")
        self.assertIn("let fn(bool) -> fn(int) -> int panic c = (b) {", self.path.read_text())
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"8\n")

    def test_builds_are_deterministic(self):
        self.source(NESTED_TYPES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


GENERIC_TYPES = """
generic T, U
map_all(list(T) xs, fn(T) -> U panic f) {
    mut list(U) out = []
    for x in xs {
        out.append(f(x))
    }
    return out
}

generic T
keep(list(T) xs, fn(T) -> bool panic wanted) {
    mut list(T) out = []
    for x in xs {
        if wanted(x) {
            out.append(x)
        }
    }
    return out
}

generic T
run(fn(T) -> T panic f, T x) {
    return f(x)
}

half(int v) {
    return v / 2.0
}

inc(int v) {
    return v + 1
}

let nums = [1, 2, 3, 4]
let floor = 2
print(map_all(nums, (v) { return v * v }), map_all(nums, half), keep(nums, (v) { return v % 2 == 0 }))
print(keep(map_all(nums, (v) { return v + floor }), (v) { return v > 4 }), map_all(["ab", "c"], (s) { return s.len() }))
let fn(int) -> int panic h = inc
let id = (v) { return v }
print(map_all(nums, h), map_all([1], id), map_all(["x"], id), run(inc, 3), run((v) { return v * 10 }, 4))
"""


class GenericFunctionTypes(CompilerCase):
    def test_function_types_use_the_generics_of_their_function(self):
        self.output(GENERIC_TYPES, "[1, 4, 9, 16] [0.5, 1.0, 1.5, 2.0] [2, 4]\n[5, 6] [2, 1]\n"
                                   "[2, 3, 4, 5] [1] [x] 4 40\n")

    def test_principal_open_function_views_share_generic_formals(self):
        expected = (b"[1, 4, 9, 16] [0.5, 1.0, 1.5, 2.0] [2, 4]\n[5, 6] [2, 1]\n"
                    b"[2, 3, 4, 5] [1] [x] 4 40\n")
        self.source(GENERIC_TYPES)
        for name in ("map_all", "keep", "run"):
            with self.subTest(name=name):
                report = self.command("lower", "--principal", name).stdout
                self.assertIn(b"(t0) ->", report)
                self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)

    def test_rejections(self):
        each = "generic T, U\neach(list(T) xs, fn(T) -> U panic f) { return f(xs[0]) }\n"
        for source, message in [
            ("generic T\nrun(fn(T) -> T panic f) { return 1 }\nprint(run((v) { return v }))",
             "fn(T) -> T panic needs the type of its argument 1 from another argument or a typed parameter"),
            (each + "print(each([1, 2], (str s) { return s }))",
             "parameter 's' of the lambda at 3:20 takes str, but fn(T) -> U panic passes int"),
            ("generic T, U\nf(fn(T) -> T panic g) { return 1 }\nprint(1)", "generic parameter must occur in the argument types"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(GENERIC_TYPES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


GENERIC_RUN_TIME = """
inc(int v) {
    return v + 1
}

dbl(int v) {
    return v * 2
}

big(int v) {
    return v > 3
}

flip(bool b) {
    return !b
}

twice(fn(int) -> int panic f, int v) {
    return f(f(v))
}

generic T
chain(list(fn(T) -> T panic) fs, fn(T) -> T panic last, T x) {
    mut list(fn(T) -> T panic) all = []; for f in fs { all.append(f) }
    all.append(last)
    mut v = x
    for f in all {
        v = f(v)
    }
    return v, all.len()
}

generic T, U
map_each(list(fn(T) -> U panic) fs, T x) {
    mut list(U) out = []
    for f in fs {
        out.append(f(x))
    }
    return out
}

generic T
apply_with(fn(fn(T) -> T panic, T) -> T panic runner, fn(T) -> T panic step, T x) {
    return runner(step, x)
}

generic T
fn(T) -> T panic pick(bool b, fn(T) -> T panic f, fn(T) -> T panic g) {
    if b {
        return f
    }
    return g
}

generic T
first_of(list(T) xs) {
    let fn(T) -> T panic same = (v) { return v }
    mut list(fn(T) -> T panic) gs = []
    gs.append(same)
    return gs[0](xs[0])
}

let list(fn(int) -> int panic) stages = [inc, dbl]
let list(fn(bool) -> bool panic) flips = [flip]
let list(fn(int) -> bool panic) checks = [big]
let k = 10
print(chain(stages, inc, 3), chain(flips, flip, true), chain(stages, (v) { return v + k }, 1))
print(map_each(stages, 3), map_each(checks, 4), apply_with(twice, inc, 3))
print(pick(true, inc, dbl)(5), pick(false, inc, dbl)(5), first_of([7]), first_of(["a"]))
"""


class GenericRunTimeFunctionTypes(CompilerCase):
    def test_generic_types_inside_lists_nested_types_and_results(self):
        self.output(GENERIC_RUN_TIME, "(9, 3) (true, 2) (14, 3)\n[4, 6] [true] 5\n6 10 7 a\n")

    def test_principal_nested_function_views_mutation_and_results(self):
        self.source(GENERIC_RUN_TIME)
        expected = b"(9, 3) (true, 2) (14, 3)\n[4, 6] [true] 5\n6 10 7 a\n"
        for name in ("chain", "map_each", "apply_with", "pick", "first_of"):
            with self.subTest(name=name):
                self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        self.assertIn(b"list((t0) -> t0)", self.command("lower", "--principal", "chain").stdout)
        self.assertIn(b"((t0) -> t0, t0) -> t0", self.command("lower", "--principal", "apply_with").stdout)
        self.assertIn(b"-> (t0) -> t0", self.command("lower", "--principal", "pick").stdout)

    def test_rejections(self):
        head = ("inc(int v) { return v + 1 }\ndbl(int v) { return v * 2 }\nbig(int v) { return v > 1 }\n"
                "generic T\nfirst_of(T x, list(fn(T) -> T panic) fs) { return fs[0](x) }\n"
                "generic T\nfn(T) -> T panic pick(bool b, fn(T) -> T panic f, fn(T) -> T panic g) {\n"
                "    if b { return f }\n    return g\n}\n")
        for source, message in [
            (head + "print(first_of(5, [dbl, inc]))",
             "cannot infer the generic types of list(fn(T) -> T panic) from this argument, "
             "pass a binding with a declared function type"),
            (head + "let list(fn(int) -> bool panic) bs = [big]\nprint(first_of(5, bs))",
             "generic 'T' requires the same type for every argument, got int and bool"),
            (head + "let list(int) xs = [1]\nprint(first_of(5, xs))", "expected list(fn(T) -> T panic), got list(int)"),
            (head + "let list(fn(int) -> int panic) fs = [inc]\nlet s = \"a\"\nprint(first_of(s, fs))",
             "generic 'T' requires the same type for every argument, got str and int"),
            (head + "let fn(int) -> int g = pick(true, inc, dbl)\nprint(g(1))",
             "cannot convert fn(int) -> int panic to fn(int) -> int"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(GENERIC_RUN_TIME)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


POINTER_TYPES = """
each_ptr(fn(int *) -> void panic f, int n) {
    mut total = 0
    for i in 0..n {
        f(&total)
    }
    return total
}

peek(fn(const int *) -> int panic f) {
    let x = 41
    return f(&x)
}

bump(int *p) {
    *p += 2
}

print(each_ptr((p) { *p += 1 }, 2), each_ptr(bump, 3), peek((p) { return *p + 1 }))
"""


class PointerFunctionTypes(CompilerCase):
    def test_function_types_pass_safe_pointers(self):
        self.output(POINTER_TYPES, "3 8 42\n")

    def test_rejections(self):
        peek = "peek(fn(const int *) -> int panic f) {\n    let x = 41\n    return f(&x)\n}\n"
        for source, message in [
            (peek + "print(peek((p) {\n    *p = 3\n    return 0\n}))", "cannot write through a const pointer"),
            (peek + "put(int *p) {\n    *p = 1\n    return 0\n}\nprint(peek(put))",
             "parameter 'p' of 'put' takes int *, but fn(const int *) -> int panic passes const int *"),
            ("bump(int *p) { *p += 2 }\nlet fn(int *) -> void panic g = bump\nprint(1)",
             "a pointer parameter in a nested or run-time function type"),
            ("run(fn(fn(int *) -> void panic) -> int panic h) { return 1 }\nprint(1)",
             "a pointer parameter in a nested or run-time function type"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(POINTER_TYPES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


CAPTURED_VALUES = """
inc(int v) {
    return v + 1
}

dbl(int v) {
    return v * 2
}

apply_all(list(int) xs, fn(int) -> int panic f) {
    mut list(int) out = []
    for x in xs {
        out.append(f(x))
    }
    return out
}

twice(fn(int) -> int panic f, int x) {
    return f(f(x))
}

let fn(int) -> int panic step = inc
let h = (x) { return step(x) * 10 }
print(h(1), apply_all([1, 2], (x) { return step(x) + 100 }), twice((x) { return step(x) }, 5))
let fn(int) -> int panic other = dbl
let k = (x) { return other(step(x)) }
let fn(int) -> int panic boxed = k
let outer = (x) { return k(x) + h(x) }
print(k(3), boxed(1), outer(1))
"""


class CapturedFunctionValues(CompilerCase):
    def test_lambdas_capture_function_values_chosen_at_run_time(self):
        self.output(CAPTURED_VALUES, "20 [102, 103] 7\n8 4 24\n")

    def test_lambdas_capture_lists_of_function_values(self):
        self.output("""
inc(int v) { return v + 1 }
dbl(int v) { return v * 2 }
let list(fn(int) -> int panic) stages = [inc, dbl]
let run_all = (x) {
    mut v = x
    for s in stages {
        v = s(v)
    }
    return v
}
let first = (x) { return stages[0](x) + stages.len() }
print(run_all(3), first(3))
""", "8 6\n")
        self.reject("inc(int v) { return v + 1 }\nmake() {\n    let list(fn(int) -> int panic) fs = [inc]\n"
                    "    return (x) { return fs[0](x) }\n}\nprint(make()(1))",
                    "a lambda that captures a function value or dynamic view borrows it, so it cannot be returned")

    def test_captured_function_values_keep_their_own_captures_alive(self):
        self.output("""
run(fn() -> str err panic f) { return f() }
let k = str(int.parse("41")) + "!"
let a = () { return k }
let fn() -> str g = a
let list(fn() -> str) all = [a]
let first = () { return g() + all[0]() }
let second = () { return first() + "?" }
let copied = second
for i in 0..1000 { _ = str(i) }
print(first(), run(second), copied(), run(() { return g() + "." }))
""", "41!41! 41!41!? 41!41!? 41!.\n")

    def test_the_capture_stays_inside_the_function_value_scope(self):
        head = "inc(int v) { return v + 1 }\n"
        bound = head + "let fn(int) -> int panic g = inc\nlet h = (x) { return g(x) }\n"
        for source, message in [
            (head + "make() {\n    let fn(int) -> int panic g = inc\n    return (x) { return g(x) }\n}\nprint(make()(1))",
             "a lambda that captures a function value or dynamic view borrows it, so it cannot be returned"),
            (head + "fn(int) -> int panic make() {\n    let fn(int) -> int panic g = inc\n"
             "    return (x) { return g(x) }\n}\nprint(make()(1))",
             "a lambda that captures a function value or dynamic view borrows it, so it cannot be returned"),
            (head + "same(f) { return f }\nlet fn(int) -> int panic g = inc\nprint(same((x) { return g(x) })(1))",
             "a lambda that captures a function value or dynamic view borrows it, so it cannot be returned"),
            (bound + "let hs = [h]\nprint(hs[0](1))", "lists of borrowed or linear values"),
            (bound + "let t = (h, 1)\nprint(t.1)", "storing a lambda that captures a function value or dynamic view"),
            (head + "mut fn(int) -> int panic f = inc\nif true {\n    let fn(int) -> int panic g = inc\n"
             "    let h = (x) { return g(x) }\n    f = h\n}\nprint(f(1))",
             "'h' ends with its block while 'f' still borrows it"),
            (head + "dbl(int v) { return v * 2 }\nmut fn(int) -> int panic g = inc\nlet h = (x) { return g(x) }\n"
             "g = dbl\nprint(h(1))", "changing 'g' after a lambda captured it"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(CAPTURED_VALUES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


CONSUMING_LAMBDAS = """
linear(close) struct Ticket { int id }

close(Ticket t) {
    id = destruct t
    print("closed", id)
}

run(fn() -> void err f) {
    f()
}

pass_on(f) {
    return f(4)
}

make(Ticket t) {
    return () { close(t) }
}

let t = Ticket(1)
let finish = () { close(t) }
finish()
let u = Ticket(2)
let doubled = (int extra) {
    close(u)
    return extra * 2
}
print(doubled(21))
let v = Ticket(3)
run(() { close(v) })
let w = Ticket(4)
print(pass_on((int x) {
    close(w)
    return x + 1
}))
let later = make(Ticket(5))
later()
"""


class ConsumingLambdas(CompilerCase):
    def test_a_lambda_can_take_a_linear_value_and_end_it_once(self):
        self.output(CONSUMING_LAMBDAS, "closed 1\nclosed 2\n42\nclosed 3\nclosed 4\n5\nclosed 5\n")

    def test_rejections(self):
        head = "linear(close) struct Ticket { int id }\nclose(Ticket t) { _ = destruct t }\nlet t = Ticket(7)\n"
        made = head + "let f = () { close(t) }\n"
        for source, message in [
            (made + "f()\nf()", "use of moved value 'f'"),
            (made + "close(t)\nf()", "use of moved value 't'"),
            (made + "print(1)", "'f' holds a captured linear value that this failure path would leave unended"),
            (made + "let n = 1", "'f' holds a captured linear value and is not called on this path, call it exactly once"),
            (made + "for i in 0..2 {\n    f()\n}", "use of moved value 'f'"),
            (head + "let f = () { return t.id }\nlet n = f()", "linear value 't' is not ended on this normal path"),
            (made + "let fn() -> void g = f\ng()",
             "a lambda that holds a captured linear value can be called only once, so it cannot be stored as a "
             "function value, call it or pass it as an argument"),
            (made + "let list(fn() -> void) gs = [f]\ngs[0]()", "can be called only once"),
            ("linear(close) struct Ticket { int id }\nclose(Ticket t) { _ = destruct t }\n"
             "run(fn() -> void f) { f(); f() }\nlet t = Ticket(7)\nrun(() { close(t) })", "use of moved value 'f'"),
            ("linear(close) struct Ticket { int id }\nclose(Ticket t) { _ = destruct t }\n"
             "run(fn() -> void f) { return 1 }\nlet t = Ticket(7)\nlet n = run(() { close(t) })",
             "'f' holds a captured linear value and is not called on this path"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(CONSUMING_LAMBDAS)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


DYNAMIC_CAPTURES = """
interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
class Cat { speak() { return "cat" } }

run(fn() -> str err f) {
    return f()
}

twice(dyn Speaker s) {
    let say = () { return s.speak() + " " + s.speak() }
    return say()
}

let dog = Dog(str(int.parse("41")) + "!")
let cat = Cat()
let dyn Speaker pet = dog
let list(dyn Speaker) all = [dog, cat]
let greet = (str to) { return pet.speak() + " greets " + to }
let chorus = () {
    mut out = ""
    for x in all {
        out = out + x.speak() + ";"
    }
    return out
}
for i in 0..1000 { _ = str(i) }
print(twice(dog), twice(cat), greet("ann"))
print(chorus(), run(chorus), run(() { return pet.speak() + "?" }))
"""


class CapturedDynamicViews(CompilerCase):
    def test_lambdas_capture_dynamic_views_and_lists_of_them(self):
        self.output(DYNAMIC_CAPTURES, "41! 41! cat cat 41! greets ann\n41!;cat; 41!;cat; 41!?\n")

    def test_dynamic_view_list_capture_and_reads_use_principal_inference(self):
        self.source(DYNAMIC_CAPTURES)
        output=self.command("run","--require-algebraic-result").stdout
        self.assertEqual(output,b"41! 41! cat cat 41! greets ann\n41!;cat; 41!;cat; 41!?\n")
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"lambda: algebraic result str",report)
        self.assertNotIn(b"inference gap:",report)
        self.source("""
interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
class Cat { speak() { return "cat" } }
noinline first(list(dyn Speaker) values,int position) { return values[position].speak() }
noinline together(list(dyn Speaker) values) {
    mut result=""
    for value in values { result=result+value.speak()+";" }
    return result
}
let dog=Dog("dog")
let cat=Cat()
let list(dyn Speaker) all=[dog,cat]
print(first(all,0),first(all,1),together(all))
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"dog cat dog;cat;\n")
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"first: algebraic result str",report)
        self.assertIn(b"together: algebraic result str",report)

    def test_the_view_owner_cannot_change_while_the_lambda_lives(self):
        program = ("interface Speaker { str speak() }\nclass Dog { str name; speak() { return this.name } }\n"
                   "dog = Dog(\"first\")\ndyn Speaker pet = dog\nsay = () { return pet.speak() }\n")
        self.output(program + "print(say())", "first\n")
        for statement in ['dog.name = "second"', 'dog = Dog("second")', 'if true { dog.name = "new" }']:
            with self.subTest(statement=statement):
                self.reject(program + statement + "\nprint(say())", "use of moved value 'say'")

    def test_the_lambda_stays_inside_the_view_scope(self):
        head = "interface Speaker { str speak() }\nclass Dog { str name; speak() { return this.name } }\n"
        named = head + "let dog = Dog(\"a\")\nlet dyn Speaker pet = dog\nlet say = () { return pet.speak() }\n"
        for source, message in [
            (head + "make(dyn Speaker s) { return () { return s.speak() } }\nprint(make(Dog(\"a\"))())",
             "a lambda that captures a function value or dynamic view borrows it, so it cannot be returned"),
            (named + "let hs = [say]\nprint(hs[0]())", "lists of borrowed or linear values"),
            (named + "let t = (say, 1)\nprint(t.1)",
             "storing a lambda that captures a function value or dynamic view"),
            (head + "mut fn() -> str f = () { return \"x\" }\nif true {\n    let dog = Dog(\"b\")\n"
             "    let dyn Speaker pet = dog\n    let say = () { return pet.speak() }\n    f = say\n}\nprint(f())",
             "'say' ends with its block while 'f' still borrows it"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(DYNAMIC_CAPTURES)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


LIST_REBINDING = """
inc(int v) {
    return v + 1
}

dbl(int v) {
    return v * 2
}

neg(int v) {
    return -v
}

run_all(list(fn(int) -> int panic) fs, int x) {
    mut v = x
    for f in fs {
        v = f(v)
    }
    return v
}

mut list(fn(int) -> int panic) stages = [inc]
print(run_all(stages, 3))
stages = [dbl, inc]
print(run_all(stages, 3), stages.len())
let list(fn(int) -> int panic) others = [neg, neg, neg]
stages = others
print(run_all(stages, 3))
let k = 100
stages = [(v) { return v + k }, stages[0]]
print(run_all(stages, 3))
"""


class FunctionListRebinding(CompilerCase):
    def test_a_mut_list_of_function_values_can_be_replaced(self):
        self.output(LIST_REBINDING, "4\n7 2\n-3\n-103\n")

    def test_function_values_can_be_appended_and_replaced_in_place(self):
        self.output("""
inc(int v) { return v + 1 }
dbl(int v) { return v * 2 }
neg(int v) { return -v }
run_all(list(fn(int) -> int panic) fs, int x) {
    mut v = x
    for f in fs {
        v = f(v)
    }
    return v
}
mut list(fn(int) -> int panic) stages = []
stages.append(inc)
stages.append(dbl)
print(run_all(stages, 3), stages.len())
stages[0] = neg
let k = 100
stages.append((v) { return v + k })
print(run_all(stages, 3), stages.len())
for i in 0..2 {
    stages.append(inc)
}
print(run_all(stages, 3), stages.len(), stages[-1](1))
""", "8 2\n94 3\n97 6 2\n")
        self.fails("inc(int v) { return v + 1 }\nmut list(fn(int) -> int panic) fs = [inc]\nfs[1] = inc", "OutOfBounds")

    def test_rejections(self):
        start = "inc(int v) { return v + 1 }\nmut list(fn(int) -> int panic) fs = [inc]\n"
        other = "this change to a list with a declared function type, use append, an index or a new list"
        for source, message in [
            (start + "fs.clear()", other),
            (start + "fs.pop()", other),
            (start + "fs.append(3)", "cannot borrow int as fn(int) -> int panic"),
            (start + "fs.append(inc, inc)", "append takes one function value"),
            (start + "fs[0] += 1", "a function value can only be replaced with '='"),
            (start + "for i in 0..2 {\n    fs.append((v) { return v + i })\n}",
             "every pass of the loop would put the same lambda into 'fs', so give it a binding outside the loop"),
            (start + "for i in 0..2 {\n    let g = (v) { return v + i }\n    fs.append(g)\n}",
             "'g' is declared again in each pass of the loop, so 'fs' cannot keep borrowing it after the pass"),
            (start + "if true {\n    let g = (v) { return v }\n    fs[0] = g\n}\nprint(fs[0](1))",
             "'g' ends with its block while 'fs' still borrows it"),
            ("inc(int v) { return v + 1 }\nlet list(fn(int) -> int panic) fs = [inc]\nfs.append(inc)",
             "cannot change immutable binding 'fs'"),
            (start + "fs += [inc]", "a function value can only be replaced with '='"),
            (start + "for i in 0..2 {\n    let g = (v) { return v + i }\n    fs = [g]\n}\nprint(fs[0](1))",
             "'g' is declared again in each pass of the loop, so 'fs' cannot keep borrowing it after the pass"),
            (start + "if true {\n    let g = (v) { return v }\n    fs = [g, inc]\n}\nprint(fs[0](1))",
             "'g' ends with its block while 'fs' still borrows it"),
            ("inc(int v) { return v + 1 }\nlet list(fn(int) -> int panic) fs = [inc]\nfs = [inc]",
             "cannot change immutable binding 'fs'"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_builds_are_deterministic(self):
        self.source(LIST_REBINDING)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


CALLABLE_FIELDS = """
generic T
dataclass Handler {
    str name
    T run
}

inc(int v) {
    return v + 1
}

let k = 10
let h = Handler("add", (v) { return v + k })
let g = Handler("inc", inc)
let pair = (inc, (int v) { return v * 3 })
mut count = 0
let steps = (() { count += 1 }, 2)
steps.0()
steps.0()
print(h.name, h.run(1), g.run(g.run(1)), pair.0(pair.1(2)), count)
"""


class CallableFields(CompilerCase):
    def test_fields_holding_function_values_can_be_called(self):
        self.output(CALLABLE_FIELDS, "add 11 3 7 2\n")

    def test_a_field_that_holds_no_function_value(self):
        self.reject("let t = (1, 2)\nprint(t.0(1))", "field '0' of (int, int) holds int, not a function value")

    def test_builds_are_deterministic(self):
        self.source(CALLABLE_FIELDS)
        images = []
        for options in (["--no-cache", "-j1"], ["-j4"], []):
            self.command("build", *options)
            images.append((self.work / "main").read_bytes())
        self.assertEqual(images[0], images[1])
        self.assertEqual(images[0], images[2])


MOVE_CLOSURES = """
dataclass Point { int x; int y }

counter(int start) {
    mut n = start
    return move () {
        n += 1
        return n
    }
}

fn() -> int panic stepper(int start) {
    mut n = start
    return move () {
        n += 10
        return n
    }
}

walker(int step) {
    mut p = Point(0, 0)
    return move (int dx) {
        p.x += dx * step
        p.y += 1
        return p.x + p.y
    }
}

apply_twice(f, x) { return f(f(x)) }

use(fn(int) -> int panic f) { return f(1) }

run() {
    mut c = counter(0)
    mut d = c
    print(c(), c(), d(), c())
    mut s = stepper(5)
    print(s(), s())
    mut w = walker(10)
    print(w(1), w(2), w(0))
    let k = 5
    mut acc = 0
    mut add = move (int v) {
        acc += v + k
        return acc
    }
    print(add(1), add(2), acc, apply_twice(add, 1), add(0))
    print(use(move (int v) { return v + k }))
}

run()
"""


class MoveClosures(CompilerCase):
    def test_move_closures_own_and_update_their_captures(self):
        expected = "1 2 1 3\n15 25\n11 32 33\n6 13 0 43 18\n6\n"
        self.output(MOVE_CLOSURES, expected)
        self.command("fmt")
        self.assertIn("return move (int dx) {", self.path.read_text())
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())

    def test_rejections(self):
        make = "counter() {\n    mut n = 0\n    return move () {\n        n += 1\n        return n\n    }\n}\n"
        for source, message in [
            (make + "let c = counter()\nprint(c())", "calling 'c' changes the values its move closure owns"),
            (make + "print(counter()())", "calling a move closure that changes what it captured other than through"),
            (make + "mut fn() -> int panic f = counter()\nprint(f())",
             "a function type for a move closure that changes what it captured"),
            ("f() {\n    let n = 0\n    mut g = move () { n += 1; return n }\n    print(g())\n}\nf()",
             "cannot change immutable binding 'n'"),
            ("f() {\n    mut n = 0\n    mut g = move () { n += 1; return n }\n    n = 4\n    print(g())\n}\nf()",
             "changing 'n' after a lambda captured it"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


FUNCTION_FIELDS = """
dataclass Button { str label; fn(int) -> int panic on_click }
dataclass Panel { Button ok; Button cancel; int clicks }

inc(int v) { return v + 1 }

make(str name) { return Button(name, (v) { return v * 2 }) }

press(Button b, int v) { return b.on_click(v) }

run() {
    mut b = Button("plus", inc)
    print(press(b, 4), make("dbl").on_click(5))
    b.on_click = (v) { return v - 100 }
    print(b.on_click(1))
    mut p = Panel(b, make("no"), 0)
    p.clicks += p.ok.on_click(200) + p.cancel.on_click(3)
    print(p.clicks, p.ok.label)
    p.cancel = Button("again", inc)
    print(p.cancel.on_click(1))
}

run()
"""


class FunctionFields(CompilerCase):
    def test_records_hold_and_call_function_values(self):
        expected = "5 10\n-99\n106 plus\n2\n"
        self.output(FUNCTION_FIELDS, expected)
        self.command("fmt")
        self.assertIn("str label; fn(int) -> int panic on_click", self.path.read_text())
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected.encode())

    def test_lists_of_records_with_function_fields(self):
        self.output("""
dataclass Op { str name; fn(int, int) -> int panic run; int weight }
dataclass Slot { Op op; bool on }

add(int a, int b) { return a + b }
sub(int a, int b) { return a - b }

total(list(Op) ops, int a, int b) {
    mut t = 0
    for op in ops { t += op.run(a, b) * op.weight }
    return t
}

main_run() {
    mut list(Op) ops = [Op("add", add, 1), Op("sub", sub, 2)]
    ops.append(Op("mul", (a, b) { return a * b }, 3))
    print(total(ops, 5, 3))
    ops[0].run = (a, b) { return 100 }
    ops[1] = Op("max", (a, b) { return a if a > b else b }, 1)
    print(total(ops, 5, 3), ops[2].name, ops[2].weight, ops[2].run(2, 2))
    mut by_weight = copy(ops)
    by_weight.sort(key=(o) { return o.weight })
    for o in by_weight { print(o.name, o.run(7, 2)) }
    let last = ops.pop()
    print(last.name, last.run(3, 3), ops.len())
    mut list(Slot) slots = [Slot(Op("s", sub, 1), true)]
    slots.append(Slot(ops[0], false))
    for s in slots { print(s.op.name, s.op.run(9, 4), s.on) }
    let head = ops[0:1]
    print(head[0].run(1, 1))
    let list(list(Op)) grid = [ops, [Op("z", add, 0)]]
    print(grid[1][0].run(20, 22), grid[0][1].name)
}

main_run()
""", "57\n150 mul 3 4\nadd 100\nmax 7\nmul 14\nmul 9 2\ns 5 true\nadd 100 false\n100\n42 max\n")

    def test_rejections(self):
        button = "dataclass B { fn(int) -> int panic f }\n"
        for source, message in [
            (button + "b = B((v) { return v })\nprint(b)", "cannot print a function value"),
            (button + "b = B((v) { return v })\nprint(b == b)", "function values cannot be compared"),
            (button + "b = B((v) { return v })\nprint(f\"{b}\")", "cannot format a dynamic view"),
            (button + "f(int k) {\n    let b = B((v) { return v + k })\n    print(b.f(1))\n}\nf(2)",
             "returning or storing a function value that captures variables"),
            (button + "b = B((v) { return v })\nprint(b.f(true))", "bool"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


TUPLE_FUNCTIONS = """
inc(int v) { return v + 1 }

run((str, fn(int) -> int panic) pair, int v) { return pair.1(v) }

(str, fn(int) -> int panic) pick(bool up) {
    if up { return ("up", inc) }
    return ("down", (v) { return v - 1 })
}

print(run(("a", inc), 4))
let (str, fn(int) -> int panic) t = pick(false)
print(t.0, t.1(10))
let name, f = pick(true)
print(name, f(10))
let list((str, fn(int) -> int panic)) all = [pick(true), pick(false), ("same", (v) { return v })]
for n, g in all {
    let h = g
    print(n, g(0), h(5))
}
for p in all { print(p.0, p.1(1)) }
"""


class TupleFunctions(CompilerCase):
    def test_tuples_hold_function_values(self):
        self.output(TUPLE_FUNCTIONS, "5\ndown 9\nup 11\nup 1 6\ndown -1 4\nsame 0 5\nup 2\ndown 0\nsame 1\n")


GENERIC_FUNCTION_FIELDS = """
generic T
dataclass Rule { str name; T limit; fn(T, T) -> bool panic check }

generic T
failures(list(Rule(T)) rules, T v) {
    mut list(str) out = []
    for r in rules {
        if !r.check(v, r.limit) { out.append(r.name) }
    }
    return out
}

below(int v, int limit) { return v < limit }

mut list(Rule(int)) rules = [Rule("max", 10, below)]
rules.append(Rule("min", 3, (v, limit) { return v >= limit }))
print(failures(rules, 2), failures(rules, 12), failures(rules, 5))
let ratio = Rule("ratio", 0.5, (v, limit) { return v <= limit })
print(ratio.check(0.25, ratio.limit), ratio.check(0.75, ratio.limit))
"""


class GenericFunctionFields(CompilerCase):
    def test_generic_records_hold_function_values(self):
        self.output(GENERIC_FUNCTION_FIELDS, "[min] [max] []\ntrue false\n")
        self.assertEqual(self.command("run", "--check-principal", "failures").stdout,
                         b"[min] [max] []\ntrue false\n")

    def test_rejections(self):
        for source, message in [
            ("generic T\ndataclass Only { fn(T) -> bool panic f }\nsmall(int v) { return v < 3 }\no = Only(small)\nprint(o.f(1))",
             "cannot infer type argument 'T' for Only"),
            ("generic T\ndataclass R { T v; fn(T) -> bool panic f }\nr = R(1, (str x) { return x == \"a\" })\nprint(r.f(1))",
             "takes str, but fn(int) -> bool panic passes int"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
