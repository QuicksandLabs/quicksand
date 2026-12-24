from support import CompilerCase


class Overrides(CompilerCase):
    def test_nearest_and_explicit_providers(self):
        self.output("""
#import <stdlib>
first() { return 11 }
second() { return 22 }
read() { return rand() }
through() { return read() }
named() {
    apply parser (rand = first) { return through() }
}
apply (alloc = lwmalloc, rand = () { return 42 }) {
    print(through(), named(), stdlib.rand())
    apply (rand = second) { print(through(), named()) }
    apply (parser.rand = second) { print(through(), named()) }
    apply (*.rand = second) { print(through(), named()) }
    print(through(), named())
}
""", "42 11 42\n22 11\n42 22\n22 22\n42 11\n")
        lowered = self.command("lower").stdout
        self.assertEqual(lowered.count(b" read("), 3)
        self.assertEqual(lowered.count(b" through("), 3)
        self.assertEqual(lowered.count(b" named("), 2)
        self.assertEqual(lowered.count(b" second("), 1)

    def test_file_defaults_and_module_qualified_scope(self):
        for name, number in [("a", 11), ("b", 12)]:
            (self.work / f"{name}.q").write_text(f"""
apply parser (rand = () {{ return {number} }})
sample() {{ return rand() }}
local() {{ apply (rand = () {{ return 17 }}) {{ return sample() }} }}
""")
        imports = '#import "a.q" as a\n#import "b.q" as b\n'
        self.output(imports + """
apply (rand = () { return 99 }) {
    print(a.sample(), b.sample(), rand())
    apply (a.parser.rand = () { return 101 }) {
        print(a.sample(), b.sample(), a.local(), rand())
    }
    apply (*.rand = () { return 102 }) { print(a.sample(), b.sample(), a.local(), rand()) }
    print(a.sample(), b.sample(), rand())
}
""", "11 12 99\n101 12 101 99\n102 102 102 102\n11 12 99\n")
        self.reject(imports + "apply (parser.rand = () { return 0 }) {}", "ambiguous scope")

    def test_file_apply_inside_function(self):
        self.output("""
apply (rand = () { return 5 })
pick() { return rand() }
f() {
    apply (rand = () { return 7 }) { print(rand(), pick()) }
    return rand()
}
print(f(), pick())
""", "7 5\n5 5\n")

    def test_test_settings_dominate_every_apply(self):
        self.source("""
apply parser (rand = () { return 0 })
roll() { apply (*.rand = () { return 1 }) { return rand() } }
test "forced" (rand = () { return 42 },) {
    apply (*.rand = () { return 2 }) { assert roll() == 42 }
    assert rand() == 42
}
test "normal" {
    assert rand() == 0
    assert roll() == 1
}
""")
        result = self.command("test")
        self.assertIn(b"PASS forced", result.stdout)
        self.assertIn(b"PASS normal", result.stdout)

    def test_mock_reaches_helpers_and_only_its_test(self):
        self.source("""
read_file(str path) { return "live" }
config(str path) { return read_file(path) }
test "isolated" {
    mock read_file(path) { return "fake" }
    assert config("name") == "fake"
}
test "original" { assert config("name") == "live" }
print(config("name"))
""")
        self.assertEqual(self.command("run").stdout, b"live\n")
        self.assertIn(b"PASS original", self.command("test").stdout)
        self.command("build")
        self.assertNotIn(b"fake", (self.work / "main").read_bytes())

    def test_inferred_mock_contract_follows_each_specialization(self):
        self.source("""
identity(x) { return x }
test "matched" {
    mock identity(x) { return x }
    assert identity(true)
    assert identity("value") == "value"
    assert identity(42) == 42
}
""")
        self.assertIn(b"PASS matched", self.command("test").stdout)
        self.reject("""
identity(x) { return x }
test "different" {
    mock identity(x) { return 1 }
    assert identity(3) == 1
    assert identity(true) == 1
}
""", "cannot convert int to bool")

    def test_mock_failure_preserves_original_success_signature(self):
        self.source("""
read(bool valid) { if !valid { return err("invalid") }; return 42 }
double_read(bool valid) { return read(valid) + read(valid) }
test "fails" {
    mock read(valid) { return err("injected") }
    match double_read(true) { ok(_) => assert false err(e) => assert e == "injected" }
}
test "works" { assert double_read(true) == 84 }
""")
        result = self.command("test").stdout
        self.assertIn(b"PASS fails", result)
        self.assertIn(b"PASS works", result)
        self.reject("""
read() { return 42 }
test "wrong failures" { mock read() { return err("injected") }; _ = read() }
""", "mock of 'read' can propagate an undeclared outcome")

    def test_mock_bounds_and_uninvoked_concrete_body(self):
        self.reject("""
pure read() { return 42 }
test "impure" { mock read() { match print(1) { err(_) => {} }; return 42 } }
""", "effect 'io.write'")
        self.reject("""
read() { return 42 }
test "unused" { mock read() { return absent_name } }
""", "undefined name")

    def test_mock_argument_defaults_use_declaration_module(self):
        (self.work / "module.q").write_text("""
_default_value() { return 31 }
read(int key = _default_value()) { return key }
""")
        self.source("""
#from "module.q" import read
test "defaults" { mock read(key) { return key }; assert read() == 31 }
""")
        self.assertIn(b"PASS defaults", self.command("test").stdout)

    def test_call_before_function_modifiers(self):
        for prefix in ("pure", "effects(none)", "pure inline", "opt(size) pure", "effects(none) noinline"):
            with self.subTest(prefix=prefix):
                self.output(f"""
print(3 + 4)
{prefix} int choose(int x) {{ return x }}
print(choose(9))
""", "7\n9\n")
                self.output(f"""
choose(int x)
{prefix}
prove ensures result == x
{{ return x }}
print(choose(7))
""", "7\n")

    def test_effect_bounds_and_mock_io(self):
        (self.work / "memory.q").write_text("""
print(int x) { assert x == 27 }
read_line(int max = 50) { return "27" }
""")
        self.output("""
#import "memory.q" as memory
load() { return int.parse(read_line(stdin, max = 3)) }
effects(panic) show() { print(load()) }
apply (io = memory) { show() }
print("ok")
""", "ok\n")
        self.reject("""
a() { print(3) }
b() { a() }
pure c() { b() }
c()
""", "effect 'io.write' via 'b'")
        self.reject("pure f() { return [1] }", "effect 'alloc'")
        self.reject("pure f(int a) { return a + 1 }", "effect 'panic'")
        self.reject("pure f() { return rand() }", "effect 'rand'")
        self.output("""
pure once() { return rand() }
g() effects(io.*) { print(once()) }
apply (rand = () { return 7 }) { g() }
""", "7\n")

    def test_context_selects_dynamic_methods(self):
        self.output("""
dyn class Base { int pick() { return 1 } }
class Child extends Base { int pick() { return rand() } }
show(dyn Base obj) { print(obj.pick()) }
apply (rand = () { return 11 }) { show(Base()); show(Child()) }
apply (rand = () { return 22 }) { show(Base()); show(Child()) }
""", "1\n11\n1\n22\n")
        self.assertEqual(self.command("lower").stdout.count(b" show("), 2)

    def test_unused_overrides_and_instance_limits(self):
        source = """
f(x) instances(1) { return x }
through(x) instances(1) { return f(x) }
apply (rand = () { return 7 }) { print(through(42)) }
apply (rand = () { return 8 }) { print(through(42)) }
"""
        self.output(source, "42\n42\n")
        self.assertEqual(self.command("lower").stdout.count(b" through("), 1)
        self.reject(source + "print(f(2.5))", "limit 1")
        self.reject("""
f() instances(1) { return rand() }
apply (rand = () { return 7 }) { print(f()) }
apply (rand = () { return 8 }) { print(f()) }
""", "overrides")

    def test_default_instance_limit(self):
        types = ["int8", "uint8", "int16", "uint16", "int", "uint32", "int64", "uint64", "double"]
        calls = [f"_ = pair(({a})1, ({b})1)" for a in types for b in types]
        source = "pair(x, y) { return x == x && y == y }\n" + "\n".join(calls)
        self.reject(source, "limit 64")
        self.source(source.replace("pair(x, y)", "pair(x, y) instances(81)"))
        self.command("check")

    def test_invalid_overrides(self):
        for source, message in [
            ("apply (rand = bad) {}", "provider"),
            ("apply (rand = () {return false}) { print(rand()) }", "return int"),
            ("apply (rannd = 1) {}", "unknown slot"),
            ("apply (parser.rand = fake) {}", "unknown override scope"),
            ("apply (rand = () {return 2}, rand = () {return 3}) {}", "duplicate override"),
            ("apply (rand = () {return rand()}) { print(rand()) }", "own slot"),
            ("apply (alloc = lwmalloc)\napply (alloc = lwmalloc)", "duplicate file-level"),
            ("foo() {}\napply (alloc = lwmalloc)", "must precede"),
            ("apply (alloc = lwmalloc)\n#import <stdio>", "imports must precede"),
            ("f() { apply (alloc = lwmalloc) }", "requires a block"),
            ("f() instances(0) {}", "positive instance"),
            ("effects(unknown) f() {}", "unknown effect"),
            ("pure f() effects(none) {}", "duplicate effect"),
            ("f() effects(io.*, io.read) {}", "overlapping effect"),
            ('test "bad" { mock missing() {} }', "unknown function"),
            ('f(int x) {}\ntest "bad" { mock f() {} }', "parameter count"),
            ('test "bad" (*.rand = nope) {}', "unqualified"),
            ('mock f() {}', "top level of a test"),
            ("apply (*.authority = bad) {}", "cannot be overridden"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


class WorkBudgets(CompilerCase):
    def test_nested_ceiling_and_independent_credits(self):
        self.output("""
run(int n) {
    outer = Budget(fuel = Fuel(80))
    inner = Fuel(100)
    work = 0
    apply (budget = outer) {
        apply (budget = inner) {
            while work < n { work++ }
        }
    }
    apply (budget = inner) {
        for _ in 1..20 { work++ }
    }
    return work
}
for i in 79..81 {
    match run(i) { ok(x) => print(x) err(OverBudget e) => print(e) }
}
""", "99\n100\nOverBudget\n")

    def test_tasks_draw_from_the_parent_balance(self):
        source = """
#from <sched> import Scheduler
work(int n) {
    apply (budget = Fuel(100)) {
        mut i = 0
        while i < n {
            i++
        }
        return i
    }
}
tasks(int n) {
    apply (budget = Fuel(80)) {
        apply (sched = Scheduler(threads = 2)) {
            let a = spawn work(n)
            let b = spawn work(n)
            return await a + await b
        }
    }
}
calls(int n) {
    apply (budget = Fuel(80)) {
        return work(n) + work(n)
    }
}
inner(int n) {
    apply (sched = Scheduler(threads = 2)) {
        mut list(int) got = []
        apply (budget = Fuel(50)) {
            let a = spawn work(n)
            let b = spawn work(n)
            got.append(await a)
            got.append(await b)
        }
        return got
    }
}
for n in [39, 40, 80] {
    match tasks(n) { ok(x) => print(x) err(OverBudget e) => print(e) }
    match calls(n) { ok(x) => print(x) err(OverBudget e) => print(e) }
}
for n in [20, 30] {
    match inner(n) { ok(x) => print(x) err(OverBudget e) => print(e) }
}
"""
        self.output(source, "78\n78\nOverBudget\nOverBudget\nOverBudget\nOverBudget\n[20, 20]\nOverBudget\n")

    def test_simulated_tasks_draw_from_the_parent_balance(self):
        self.source("""
work(int n) {
    mut i = 0
    while i < n {
        i++
    }
    return i
}
split(int n) {
    apply (budget = Fuel(80)) {
        a = spawn work(n)
        b = spawn work(n)
        return await a + await b
    }
}
sim "shared balance" (runs=20, sched=Sim(threads=2)) {
    match split(30) {
        ok(x) => assert x == 60
        err(OverBudget e) => assert false
    }
    match split(45) {
        ok(x) => assert false
        err(OverBudget e) => event "over"
    }
}
""")
        result = self.command("sim", "--seed=1")
        self.assertIn(b"PASS shared balance (20 cases", result.stdout)
        self.assertIn(b"event over: 20", result.stdout)

    def test_siblings_and_repeated_activation_share_only_unspent_work(self):
        self.output("""
run(int n) {
    b = Fuel(n)
    work = 0
    for _ in 1..2 {
        apply (budget = b) {
            apply (budget = Fuel(100)) {
                for _ in 1..3 { work++ }
            }
        }
    }
    return work
}
for i in 5..6 {
    match run(i) { ok(x) => print(x) err(OverBudget e) => print(e) }
}
""", "OverBudget\n6\n")

    def test_scope_exit_on_break_continue_and_return(self):
        self.output("""
work(int credits) {
    b = Fuel(credits)
    for i in 1..10 {
        apply (budget = b) {
            if i == 1 { continue }
            if i == 2 { break }
        }
    }
    apply (budget = b) { return read() }
}
read() { return 19 }
print(read())
for i in 0..1 {
    match work(i) { ok(x) => print(x) err(OverBudget e) => print(e) }
}
apply (budget = Fuel(2)) { print(read()) }
""", "19\nOverBudget\n19\n19\n")
        self.assertEqual(self.command("lower").stdout.count(b" read("), 2)

    def test_failed_attempts_consume_credit_and_restore_parent(self):
        self.output("""
attempt() {
    apply (budget = Fuel(100)) {
        i = 0
        while i < 2 { i++ }
        return err("rejected")
    }
}
run() {
    b = Fuel(4)
    apply (budget = b) {
        match attempt() { err(_) => {} }
    }
    apply (budget = b) { print("last") }
    apply (budget = b) { print("over") }
}
match run() { err(OverBudget e) => print(e) }
print("done")
""", "last\nOverBudget\ndone\n")

    def test_quota_applies_to_recursion_callbacks_and_comprehensions(self):
        self.fails("""
int err(OverBudget) panic loop(int n) { return n if n == 0 else loop(n-1) }
apply (budget = Fuel(3)) { loop(3) }
""", "OverBudget", "err")
        self.fails("""
apply (budget = Fuel(0), rand = () { return 2 }) { _ = rand() }
""", "OverBudget", "err")
        self.fails("""
apply (budget = Fuel(2)) { _ = [i for i in 1..3] }
""", "OverBudget", "err")
        self.fails("apply (budget = Fuel(1)) { while true {} }", "OverBudget", "err")

    def test_no_io_after_exhaustion(self):
        self.source('apply (budget = Fuel(1)) { print(1); print(2) }')
        result = self.command("run", status=1)
        self.assertIn(b"OverBudget", result.stderr)
        self.assertEqual(result.stdout, b"1\n")

    def test_invalid_credit(self):
        for source, diagnostic in [
            ("apply (budget = Fuel(-1)) {}", "negative"),
            ("apply (budget = Fuel(1, 2)) {}", "work allowance"),
            ("apply (budget = Budget(bytes=1)) {}", "expected Budget"),
            ("b = 1; apply (budget = b) {}", "Fuel or Budget"),
            ("mut b = Fuel(3)", "immutable"),
            ("b = Fuel(3); c = b; print(c)", "work allowance"),
            ("b = Fuel(3); b = Fuel(4)", "immutable"),
            ("b = Fuel(3); apply (budget=b) { apply (budget=b) {} }", "already active"),
            ("apply (*.budget = Fuel(3)) {}", "cannot be overridden"),
            ("apply (budget = Fuel(read_line(stdin).len())) {}", "tainted"),
        ]:
            with self.subTest(source=source):
                self.reject(source, diagnostic)
        self.fails("""
f(int n) { apply (budget = Fuel(n)) { print(1) } }
f(-1)
""", "OverBudget", "err")


class ScopedStorage(CompilerCase):
    def test_dependent_allocator_changes_capacity_and_summary(self):
        self.output("""
compute(int n) {
    a = [x for x in 1..n]
    return a.len()
}
wrapped(int n) {
    apply parser (alloc = lwmalloc) { return compute(n) }
}
print(wrapped(64))
apply (parser.alloc = pool(64)) {
    match wrapped(64) { ok(n) => print(n) err(OutOfMemory e) => print(e) }
}
apply (parser.alloc = pool(capacity = 4KiB)) {
    print(wrapped(64))
}
apply (parser.alloc = arena) { print(wrapped(150000)) }
""", "64\nOutOfMemory\n64\n150000\n")
        lowered = self.command("lower").stdout
        self.assertEqual(lowered.count(b" wrapped("), 4)
        self.assertEqual(lowered.count(b" compute("), 4)
        bounds = self.command("bounds").stdout
        for note in (b"fixed pool: 64 bytes", b"fixed pool: 4096 bytes", b"arena: retained"):
            self.assertIn(note, bounds)

    def test_region_lifetimes_do_not_escape(self):
        for alloc in ("arena", "arena()", "pool(2KiB)"):
            with self.subTest(allocator=alloc):
                self.reject(f"""
f() {{
    apply (alloc = {alloc}) {{
        a = [1, 2, 3]
        return a[:2]
    }}
}}
""", "cannot outlive")
                self.reject(f"""
f() {{
    apply (alloc = {alloc}) {{
        a = [1, 2, 3]
        return (a, 3)
    }}
}}
""", "cannot outlive")
                self.reject(f"""
a = [0]
apply (alloc = {alloc}) {{ a.append(42) }}
print(a)
""", "outer binding")
                self.reject(f"""
a = "old"
apply (alloc = {alloc}) {{ a = str(1) }}
print(a)
""", "outer binding")
                self.reject(f"""
code = 7
apply (alloc = {alloc}) {{ err(str(code)) }}
""", "cannot outlive")
        self.reject("""
f() { apply decoder (alloc = lwmalloc) { return [1, 2, 3] } }
apply (decoder.alloc = pool(128)) { print(f()) }
""", "cannot outlive")

    def test_inherited_region_can_return_to_the_owner(self):
        self.output("""
build() { return [str(i) for i in 1..4] }
plain() { apply (alloc = arena) { return "constant" } }
view(list(int) data) { apply (alloc = arena) { return data[1:] } }
apply (alloc = pool(4KiB)) {
    a = build()
    b = copy(a)
    b.append("tail")
    print(a, b)
}
apply (alloc = arena) { print(build()) }
print(plain(), view([4, 5, 6]))
""", "[1, 2, 3, 4] [1, 2, 3, 4, tail]\n[1, 2, 3, 4]\nconstant [5, 6]\n")

    def test_heap_limits_also_apply_to_preallocated_storage(self):
        self.output("""
deny() heap(0) { return [1, 2, 3].len() }
fit() heap(512) { return [7, 8, 9].len() }
exercise() {
    print(fit())
    match deny() { err(OutOfMemory e) => print(e) }
    print(fit())
}
apply (alloc = arena) { exercise() }
apply (alloc = pool(2KiB)) { exercise() }
""", "3\nOutOfMemory\n3\n" * 2)
        self.fails("""
deny() heap(256) { apply (alloc = pool(256)) { print(1) } }
deny()
""", "OutOfMemory", "err")
        self.reject("""
f() heap(4096, static) { apply (alloc = arena) { print(1) } }
""", "unknown heap bound")

    def test_wildcards_cannot_bypass_fixed_limits(self):
        self.fails("""
small() {
    apply (alloc = pool(32)) {
        return [1, 2, 3, 4, 5].len()
    }
}
apply (*.alloc = lwmalloc) { print(small()) }
""", "OutOfMemory", "err")
        self.fails("""
small() {
    apply (alloc = pool(32)) {
        apply (alloc = arena) { return [1, 2].len() }
    }
}
print(small())
""", "OutOfMemory", "err")

    def test_allocator_exit_on_every_control_path(self):
        self.output("""
bad(int i) {
    apply (alloc = pool(32)) {
        if i == 1 { return err("failed") }
        if i == 2 { panic("failed") }
        return [1, 2, 3, 4, 5].len()
    }
}
for i in 1..3 {
    match bad(i) { err(e) => print(e) panic(e) => print(e) }
    print([1, 2, 3, 4, 5].len())
}
for i in 1..1000 {
    apply (alloc = arena) {
        if i == 1000 { break }
        _ = [str(i), str(i)]
        continue
    }
}
print("done")
""", "failed\n5\nfailed\n5\nOutOfMemory\n5\ndone\n")

    def test_file_default_and_test_pool(self):
        (self.work / "helper.q").write_text("""
apply parser (alloc = arena)
read(int x) { return [i for i in 1..x].len() }
""")
        self.output("""
#import "helper.q" as lib
print(lib.read(100))
apply (lib.parser.alloc = pool(32)) {
    match lib.read(100) { err(e) => print(e) }
}
print(lib.read(100))
""", "100\nOutOfMemory\n100\n")
        self.source("""
read() { return [1, 2, 3, 4, 5].len() }
test "tiny" (alloc = pool(32)) {
    match read() { ok(_) => assert false err(OutOfMemory _) => {} }
}
test "big" (alloc = pool(4KiB)) { assert read() == 5 }
""")
        self.assertIn(b"PASS tiny", self.command("test").stdout)

    def test_invalid_pool_sizes(self):
        for bad in ["-1", "capacity = 1.5", "1_000_000MiB", "size", "16, 32"]:
            with self.subTest(size=bad):
                self.reject(f"apply (alloc = pool({bad})) {{ print(1) }}", "error")
