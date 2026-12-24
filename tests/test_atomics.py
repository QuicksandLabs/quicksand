import json
import os
import random
import struct
import subprocess

from support import CompilerCase


class Atomics(CompilerCase):
    widths = (8, 16, 32, 64)

    def test_all_actions_and_result_order(self):
        body = """
print(n.load(), n.add(3), n.fetch_add(2), n.sub(1), n.fetch_sub(4), n.load())
print(n.compare_swap(5, 9), n.cas(5, 10), n.swap(15), n.load())
n.store(7)
print(n.load())
"""
        for declaration in ("atomic int n = 5", "atomic long long n = 5"):
            for local in (False, True):
                text = declaration + "\n" + body
                with self.subTest(local=local, declaration=declaration):
                    self.output("main() {\n" + text + "\n}" if local else text,
                                "5 8 8 9 9 5\ntrue false 9 15\n7\n")

    def test_boolean(self):
        self.output("""
atomic bool yes = true
atomic bool no
print(yes.load(), no.load())
print(no.cas(false, true), yes.compare_swap(false, true), no.load())
yes.store(false, release)
print(yes.swap(true, acquire), yes.load(relaxed))
""", "true false\ntrue false true\nfalse true\n")

    def test_checked_minimum_and_maximum(self):
        for signed in (True, False):
            for bits in self.widths:
                high = (1 << (bits - signed)) - 1
                low = -(1 << (bits - 1)) if signed else 0
                name = ("int" if signed else "uint") + str(bits)
                with self.subTest(name=name):
                    self.output(f"""
atomic {name} counter = {high}
match counter.add(1) {{ panic(reason) => print(reason) }}
match counter.fetch_add(1) {{ panic(reason) => print(reason) }}
print(counter.load(), counter.swap({low}))
match counter.sub(1) {{ panic(reason) => print(reason) }}
match counter.fetch_sub(1) {{ panic(reason) => print(reason) }}
print(counter.load(), counter.cas({low}, {high}), counter.load())
""", "IntegerOverflow\n" * 2 + f"{high} {high}\n" +
                                "IntegerOverflow\n" * 2 + f"{low} true {high}\n")

    def test_wrapping_at_each_width(self):
        for signed in (True, False):
            for bits in self.widths:
                high = (1 << (bits - signed)) - 1
                low = -(1 << (bits - 1)) if signed else 0
                name = ("int" if signed else "uint") + str(bits)
                with self.subTest(name=name):
                    self.output(f"""
main() {{
    atomic wrap {name} n = {high}
    print(n.fetch_add(1), n.load(), n.fetch_sub(1), n.load())
    print(n.add(1), n.sub(1))
}}
""", f"{high} {low} {low} {high}\n{low} {high}\n")

    def test_nested_arguments(self):
        self.output("""
atomic int counter
print(counter.compare_swap(counter.load(), counter.add(1)), counter.load())
print(counter.swap(counter.fetch_add(2)), counter.load())
counter.store(counter.add(2))
print(counter.load())
""", "false 1\n3 1\n3\n")

    def test_negative_deltas(self):
        self.output("""
atomic int8 a = -42
atomic wrap int16 b = -42
print(a.add(-1), a.sub(-2), a.fetch_sub(-3), a.load())
print(b.add(-1), b.sub(-2), b.fetch_sub(-3), b.load())
""", "-43 -41 -41 -38\n-43 -41 -41 -38\n")

    def test_stack_cells_do_not_alias(self):
        self.output("""
work(int start) {
    atomic int a = start
    atomic int b = start + 1
    for i in 0..99 { a.add(i); b.store(a.load() + b.load()) }
    return a.load(), b.load()
}
print(work(0))
print(work(1))
""", "(4950, 166651)\n(4951, 166752)\n")

    def test_native_orders(self):
        self.source("""
atomic int n
atomic wrap int count
n.store(1, release)
print(n.load(order = acquire), n.swap(3, acq_rel), n.load(relaxed))
print(n.cas(3, 4, seq_cst), n.fetch_sub(2, relaxed), n.load())
print(count.fetch_add(1), count.fetch_sub(2), count.load())
""")
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"lock cmpxchg", listing)
        self.assertEqual(listing.count(b"lock xadd"), 2)
        self.assertNotIn(b"mfence", listing)
        self.assertEqual(self.command("run").stdout, b"1 1 3\ntrue 4 2\n0 1 -1\n")

    def test_only_sequential_store_needs_exchange(self):
        for order in ("", ", seq_cst", ", release", ", relaxed"):
            with self.subTest(order=order):
                self.source(f"atomic int a\na.store(4{order})\nprint(a.load())")
                listing = self.command("build", "--asm").stdout
                self.assertEqual(b"xchg " in listing, order in ("", ", seq_cst"))

    def test_pure_bound(self):
        self.reject("atomic int n\npure f() { return n.load() }\nprint(f())", "thread.atomic")
        self.output("atomic int n\neffects(thread.atomic) f() { return n.load() }\nprint(f())", "0\n")

    def test_errors(self):
        for source, why in [
            ("atomic int n\nprint(n)", "atomic operation"),
            ("main() { atomic int n; print(n) }", "atomic operation"),
            ("main() { atomic int n; n = 1 }", "immutable binding"),
            ("atomic int n\nn = 2", "shadow atomic"),
            ("atomic int n\natomic int n", "duplicate atomic"),
            ("atomic int n\nn() { return 1 }", "conflicts with a function"),
            ("atomic str n", "integer or bool"),
            ("atomic float n", "integer or bool"),
            ("atomic int n = 4 + 5", "literal initializer"),
            ("atomic bool n\nn.add(1)", "arithmetic needs an integer"),
            ("atomic bool n\nn.fetch_sub(1)", "arithmetic needs an integer"),
            ("atomic int n\nn.store(false)", "cannot convert"),
            ("atomic int n\nn.cas(1)", "expects 2 positional"),
            ("atomic int n\nn.swap()", "expects 1 positional"),
            ("atomic int n\nn.pop()", "unknown atomic"),
            ("atomic int n\nprint(n.store(1))", "produces no value"),
        ]:
            with self.subTest(source=source):
                self.reject(source, why)

    def test_bad_orders(self):
        for call in ("load(release)", "load(acq_rel)", "store(0, acquire)",
                     "store(0, acq_rel)", "swap(1, other)", "load(1)",
                     "load(acquire, relaxed)", "store(0, wrong=relaxed)"):
            with self.subTest(call=call):
                self.reject("atomic int n\nn." + call, "memory order")

    def test_elf_segments_and_alignment(self):
        declarations = """
atomic uint8 a = 1
atomic uint64 b = 2
atomic uint16 c = 3
atomic uint32 d = 4
atomic bool e = true
"""
        body = "print(a.load(), b.load(), c.load(), d.load(), e.load())"
        for prefix, count in [("", 3), ("t = [1,2,3]\nassert t.pop() == 3\n", 4)]:
            with self.subTest(count=count):
                self.source(declarations + prefix + body)
                self.command("build", "--layout")
                image = (self.work / "main").read_bytes()
                self.assertEqual(struct.unpack_from("<H", image, 56)[0], count)
                segments = [struct.unpack_from("<II6Q", image, 64 + i * 56) for i in range(count)]
                self.assertEqual(segments[0][:2], (1, 5))
                if count == 4:
                    self.assertEqual(segments[1][:2], (1, 4))
                header = segments[-2]
                self.assertEqual(header[:2], (1, 6))
                self.assertEqual(header[2] % 4096, 0)
                self.assertEqual(header[2:5], (header[2],) * 3)
                self.assertEqual(header[5:], (0, 16, 4096))
                self.assertGreaterEqual(header[2], segments[-3][3] + segments[-3][6])
                self.assertEqual(segments[-1][:2], (0x6474E551, 6))
                self.assertEqual(self.command("run").stdout, b"1 2 3 4 true\n")

    def test_elf_placement(self):
        self.output("""
atomic int n = 6
section .work exec align=8192 { bump() { return n.add(1) } }
print(bump(), bump())
""", "7 8\n")
        self.command("build", "--layout")
        self.assertIn(b"bytes match", self.command("verify", "main", "--file", self.path, status=1).stderr)

    def test_unused_project_globals_warn_and_keep_storage(self):
        for body, expected in [('print("Hello, world!")', b"Hello, world!\n"),
                               ('f(int a) { return a * a }\nprint(f(3))', b"9\n")]:
            self.source(body)
            self.command("build")
            image = (self.work / "main").read_bytes()
            self.source(body + "\natomic uint64 unused = 1000")
            warning = self.command("build").stderr
            self.assertIn(b"unused global 'unused'", warning)
            saved = (self.work / "main").read_bytes()
            self.assertEqual(struct.unpack_from("<H", saved, 56)[0], 3)
            header = struct.unpack_from("<II6Q", saved, 64 + 56)
            self.assertEqual(header[:2], (1, 6))
            self.assertEqual(header[5:], (0, 8, 4096))
            self.assertLess(len(saved) - len(image), 128)
            self.assertEqual(self.command("build").stderr, warning)
            self.assertIn(b"warnings treated as errors", self.command("build", "-Werror", status=1).stderr)
            self.assertEqual(self.command("run", "--no-cache").stdout, expected)
            self.assertEqual(self.command("build", "--no-cache").stderr, warning)
            self.assertEqual((self.work / "main").read_bytes(), saved)

    def test_unused_dependency_globals_and_functions_have_no_footprint(self):
        shared = self.work / "shared"
        shared.mkdir()
        lib = shared / "lib.q"
        lib.write_text("answer() { return 7 }\n")
        self.source('#from "workspace:shared" import answer\nprint(answer())')
        self.command("build", "-Werror")
        baseline = (self.work / "main").read_bytes()
        lib.write_text("""answer() { return 7 }
atomic uint64 unused = 1000
dormant() { print("dependency-only",unused.load()) }
""")
        for args in [("-j4",), ("-j2",), ("--no-cache", "-j1")]:
            self.command("build", "-Werror", *args)
            self.assertEqual((self.work / "main").read_bytes(), baseline)
        self.source('#from "workspace:shared" import dormant\ndormant()')
        self.assertEqual(self.command("run", "-Werror").stdout, b"dependency-only 1000\n")
        self.assertEqual(self.command("run", "-Werror", "--no-cache").stdout, b"dependency-only 1000\n")

    def test_unused_project_global_can_be_referenced_only_by_a_test(self):
        self.source('atomic int n = 42\ntest "value" { assert n.load() == 42 }\nprint(4)')
        self.command("build", "-Werror")
        self.assertEqual(self.command("test", "-Werror").stdout, b"PASS value\n")

    def test_reuse_and_baseline(self):
        self.source("""
atomic uint64 a = 12345678987654
atomic uint64 b = 555
read_a() { return a.load() }
read_b() { return b.load() }
print(read_a(), read_b(), a.fetch_sub(1), read_a())
""")
        qemu = os.environ.get("QS_QEMU")
        for target in ("v1", "v3", "v4"):
            with self.subTest(target=target):
                args = ["build", "--target=" + target, "--asm"]
                listing = self.command(*args).stdout
                image = (self.work / "main").read_bytes()
                self.assertNotIn(b"cpuid", listing)
                self.assertNotIn(b"xgetbv", listing)
                self.assertEqual(self.command(*args).stdout, listing)
                self.assertEqual(self.command(*args, "--no-cache").stdout, listing)
                self.assertEqual((self.work / "main").read_bytes(), image)
                command = [qemu, "-cpu", "qemu64", "./main"] if qemu else ["./main"]
                run = subprocess.run(command, cwd=self.work, capture_output=True, timeout=10)
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(run.stdout, b"12345678987654 555 12345678987654 12345678987653\n")

    def test_test_case_isolation(self):
        self.source("""
atomic int zero
atomic long long nonzero = -1
test "first" { assert zero.add(4) == 4; assert nonzero.sub(1) == -2 }
test "second" { assert zero.add(8) == 8; assert nonzero.sub(2) == -3 }
""")
        self.assertEqual(self.command("test").stdout, b"PASS first\nPASS second\n")

    def test_concurrent_checked_and_wrapping(self):
        self.output("""
atomic int count
atomic wrap uint64 steps
worker() {
    for i in 0..9999 {
        count.add(1)
        steps.fetch_add(1, relaxed)
    }
}
thread.scope { for i in 0..7 { thread.start(worker) } }
print(count.load(), steps.load())
""", "80000 80000\n")

    def test_compare_exchange_contention(self):
        self.output("""
atomic int count
worker() {
    for i in 0..3999 {
        while true {
            prior = count.load()
            if count.compare_swap(prior, prior + 1) { break }
        }
    }
}
thread.scope { for i in 0..7 { thread.start(worker) } }
print(count.load())
""", "32000\n")

    def test_concurrent_overflow_is_not_published(self):
        self.output("""
atomic int8 count
atomic int failures
worker() {
    for i in 0..99 {
        match count.fetch_add(1) { panic(_) => failures.add(1) }
    }
}
thread.scope { for i in 0..7 { thread.start(worker) } }
print(count.load(), failures.load())
""", "127 673\n")

    def test_scheduler_actions_are_not_folded(self):
        self.output("""
atomic int x = 2
work() {
    for i in 0..1999 { x.add(1) }
}
apply (sched = Scheduler(threads = 4)) {
    a = spawn work()
    b = spawn work()
    c = spawn work()
    work()
    await c
    await b
    await a
}
print(x.load())
""", "8002\n")

    def test_stack_pointer_worker(self):
        self.output("""
worker(atomic long long *left) {
    for i in 0..999 { left->fetch_sub(1) }
}
main() {
    atomic long long left = 8000
    thread.scope { for i in 0..7 { thread.start(worker, &left) } }
    print(left.load())
}
""", "0\n")

    def test_shared_alias_and_forwarding(self):
        self.output("""
exchange(atomic int *a, atomic int *b) {
    a->store(42, release)
    print(b->load(acquire), a->compare_swap(42, 6), b->swap(5))
}
forward(atomic int *p) { exchange(p, p) }
main() {
    atomic int x
    forward(&x)
    print(x.load())
}
""", "42 true 6\n5\n")

    def test_inline_stack_pointer(self):
        self.output("""
inline change(atomic wrap uint8 *p, wrap uint8 x) {
    return p->fetch_add(x, relaxed)
}
main() {
    atomic wrap uint8 n = 252
    print(change(&n, 6), n.load())
    print(change(&n, 254), n.load())
}
""", "252 2\n2 0\n")

    def test_two_pointer_arguments(self):
        self.output("""
work(int x, atomic int *a, atomic int *b) {
    for i in 0..499 { a->add(x); b->sub(x) }
}
main() {
    atomic int first
    atomic int second = 9
    thread.scope { for i in 1..8 { thread.start(work, i, b = &second, a = &first) } }
    print(first.load(), second.load())
}
""", "18000 -17991\n")

    def test_global_borrow_can_outlive_caller(self):
        self.output("""
atomic int value = 40
worker(atomic int *p) { return p->add(2) }
begin() { return thread.start(worker, &value) }
print(join(begin()), value.load())
""", "42 42\n")
        report=self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"begin: algebraic result Thread(int)",report)
        self.assertNotIn(b"inference gap:",report)
        self.reject("""
worker(atomic int *p) { return p->add(2) }
begin() { atomic int value=40; return thread.start(worker,&value) }
print(join(begin()))
""", "a thread borrowing a stack atomic cannot escape its owner")

    def test_borrow_and_await_in_assertion(self):
        self.source("""
worker(atomic long long *left) { return left->fetch_sub(1) }
test "borrow" (sched=Scheduler(threads=3)) {
    atomic long long n = 4
    t = spawn worker(&n)
    assert await t == 4
    assert n.load() == 3
}
""")
        self.assertEqual(self.command("test").stdout, b"PASS borrow\n")

    def test_borrow_after_both_join_branches(self):
        self.output("""
inc(atomic int *p) { return p->add(1) }
main() {
    for i in 0..3 {
        atomic int n = i
        t = thread.start(inc, &n)
        if i == 0 { print(join(t)) } else { moved = t; print(join(moved)) }
    }
}
""", "1\n2\n3\n4\n")

    def test_borrow_across_iteration(self):
        head = "inc(atomic int *p) { return p->add(1) }\nmain() {\n"
        for body in (
            "thread.scope { for i in 0..2 { atomic int n = i; thread.start(inc, &n) } }",
            "apply (sched = Scheduler()) { for i in 0..2 { atomic int n = i; spawn inc(&n) } }",
            "for i in 0..2 { atomic int n = i; t=thread.start(inc,&n); if i==0 { print(join(t)) } }",
        ):
            with self.subTest(body=body):
                self.reject(head + body + "\n}", "when it is reinitialized")

    def test_repeated_borrow_ending_inside_loop(self):
        head = "inc(atomic int *p) { return p->add(1) }\nmain() { for i in 0..2 { atomic int n = i\n"
        for body in (
            "thread.scope { thread.start(inc, &n) }",
            "t = thread.start(inc, &n); _ = join(t)",
            "apply (sched = Scheduler(threads=2)) { t = spawn inc(&n); _ = await t }",
            "apply (sched = Scheduler(threads=2)) { spawn inc(&n) }",
        ):
            with self.subTest(body=body):
                self.output(head + body + "\nprint(n.load())\n} }", "1\n2\n3\n")

    def test_atomic_borrow_is_not_a_number(self):
        head = "read(atomic int *p) { return p->load() }\n"
        for source, why in [
            ("atomic int n\nprint(&n)", "requires an atomic pointer"),
            ("atomic int n\nprint(read(n))", "use '&'"),
            ("print(read(1))", "atomic address"),
            ("main() { x = 1; print(read(&x)) }", "atomic address"),
            ("atomic uint32 n\nprint(read(&n))", "pointer to atomic int"),
            ("atomic wrap int n\nprint(read(&n))", "pointer to atomic int"),
            ("atomic int64 n\nprint(read(&n))", "pointer to atomic int"),
            ("bad(atomic int *p) { return p }", "atomic operation"),
            ("bad(atomic int *p) { return read(&p) }", "address of an atomic pointer"),
            ("bad(atomic int *p) { return p.load() }", "use '->'"),
            ("bad(atomic int *p = 0) { return p->load() }", "cannot have a default"),
            ("atomic int n\nprint(n->load())", "use '.'"),
            ("x = 1\nprint(x->load())", "expected an atomic pointer"),
            ("bad() { atomic int n; become read(&n) }", "borrowed arguments"),
        ]:
            with self.subTest(source=source):
                self.reject(head + source, why)

    def test_worker_cannot_outlive_atomic(self):
        head = "work(atomic int *p) { return p->load() }\n"
        for source, why in [
            ("bad() { atomic int n; return thread.start(work, &n) }\nprint(join(bad()))", "cannot escape"),
            ("finish(t) { return join(t) }\nmain() { atomic int n; print(finish(thread.start(work, &n))) }",
             "must be joined by its owner"),
            ("bad(atomic int *p) { return thread.start(work,p) }", "cannot escape"),
            ("late() { atomic int n; t = spawn work(&n); return await t }\n"
             "apply (sched = Scheduler(threads=2)) { print(late()) }", "local scheduler"),
        ]:
            with self.subTest(source=source):
                self.reject(head + source, why)

    def test_queries_and_formatter(self):
        self.source("""
atomic int n
read(atomic int*p){return p->load()}
main(){atomic int cell; cell.store(5);print(read(&n),read(&cell))}
""")
        self.command("fmt")
        formatted = self.path.read_text()
        self.assertIn("read(atomic int *p)", formatted)
        self.assertIn("p->load()", formatted)
        self.assertIn("read(&n)", formatted)
        self.command("fmt")
        self.assertEqual(self.path.read_text(), formatted)
        self.assertEqual(self.command("run").stdout, b"0 5\n")
        def query(sql):
            return json.loads(self.command("query", "--format", "json", sql).stdout)
        self.assertEqual(query("select signature from functions where name='read'"),
                         [{"signature": "atomic int * -> int"}])
        self.assertEqual(query("select effect from effects where function='read'"),
                         [{"effect": "thread.atomic"}])
        for name, expected, count in [("n", "atomic int", 2), ("p", "atomic int *", 2), ("cell", "atomic int", 3)]:
            self.assertEqual(query(f"select name,type from refs where name='{name}'"),
                             [{"name": name, "type": expected}] * count)

    def test_atomic_sequences_against_model(self):
        randomizer = random.Random(77631)
        for bits in self.widths:
            for signed in (True, False):
                for wrap in (True, False):
                    high = (1 << (bits - signed)) - 1
                    low = high + 1 - (1 << bits)
                    name = ("wrap " if wrap else "") + ("int" if signed else "uint") + str(bits)
                    source = [f"exercise(atomic {name} *p) {{"]
                    expected = []
                    current = 0
                    for _ in range(96):
                        op = randomizer.choice(("fetch_add", "fetch_sub", "add", "sub", "swap", "store", "cas", "load"))
                        delta = randomizer.choice((low, high, 1, randomizer.randint(low, high)))
                        if op in ("store", "swap"):
                            call = f"p->{op}({delta})"
                            statement = call if op == "store" else f"print({call})"
                            if op == "swap":
                                expected.append(str(current))
                            current = delta
                        elif op == "cas":
                            prior = randomizer.choice((current, low, high))
                            statement = f"print(p->cas({prior}, {delta}))"
                            expected.append(str(prior == current).lower())
                            if prior == current:
                                current = delta
                        elif op == "load":
                            statement = "print(p->load())"
                            expected.append(str(current))
                        else:
                            next_value = current + (delta if op.endswith("add") else -delta)
                            call = f"p->{op}({delta})"
                            if wrap:
                                next_value = low + (next_value - low) % (1 << bits)
                                statement = f"print({call})"
                            else:
                                statement = f"match {call} {{ ok(x) => print(x) panic(e) => print(e) }}"
                            if next_value < low or next_value > high:
                                expected.append("IntegerOverflow")
                            else:
                                expected.append(str(current if op.startswith("fetch") else next_value))
                                current = next_value
                        source.extend([statement, "print(p->load())"])
                        expected.append(str(current))
                    source.extend(["}", f"main() {{ atomic {name} n; exercise(&n) }}"])
                    with self.subTest(name=name):
                        self.output("\n".join(source), "\n".join(expected) + "\n")
