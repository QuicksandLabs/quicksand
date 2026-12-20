import random
import subprocess

import test_context_db
import test_linear
from support import CompilerCase


class NativeCleanup(CompilerCase):
    def equivalent(self, source, expected=None, status=0):
        results = []
        for style in ["noinline", "inline"]:
            self.source(source.replace("STYLE", style))
            result = self.command("run", status=status)
            self.assertNotIn(b"storage imbalance", result.stderr)
            results.append((result.stdout, result.stderr))
            if expected is not None:
                self.assertEqual(result.stdout.decode(), expected)
        self.assertEqual(results[0], results[1])
        return results[1]

    def test_inline_runtime_scopes_restore_outer_pool(self):
        self.equivalent("""
STYLE attempt(int i) {
    apply (alloc = pool(32)) {
        if unlikely i == 1 { return err("failed") }
        if i == 2 { panic("failed") }
        if i == 3 { return none }
        return [1, 2, 3, 4, 5].len()
    }
}
STYLE nested(int i) {
    apply (alloc = arena) {
        tokens = [str(i), str(i + 1)]
        result = attempt(i)
        return result + tokens.len()
    }
}
apply (alloc = pool(32KiB)) {
    peel(1) unroll(3) for i in 1..4 {
        match nested(i) {
            err(e) => print(e)
            panic(e) => print(e)
            none => print("none")
        }
        print([1, 2, 3, 4, 5].len())
    }
}
print("done")
""", "failed\n5\nfailed\n5\nnone\n5\nOutOfMemory\n5\ndone\n")

    def test_inline_managed_results_and_early_return(self):
        self.equivalent("""
STYLE tails(list(str) data, int pos) {
    apply (alloc = arena) {
        peel(2) for i in 0..5 {
            if i < pos { continue }
            if i >= 3 { break }
            return data[i:]
        }
        return data[0:0]
    }
}
xs = [str(i) for i in 1..4]
unroll(3) for pos in 0..5 {
    ys = tails(xs, pos)
    ys.append("last")
    print(xs, ys)
}
""", "".join(f"[1, 2, 3, 4] [{', '.join([str(i) for i in range(pos + 1, 5)] + ['last'])}]\n"
             if pos < 3 else "[1, 2, 3, 4] [last]\n" for pos in range(6)))

    def test_inline_budget_unwinding_does_not_refund_attempted_work(self):
        self.equivalent("""
STYLE attempt() {
    apply (budget = Fuel(100)) {
        i = 0
        while i < 2 { i++ }
        return err("rejected")
    }
}
STYLE run() {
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

    def test_inline_nested_authority_failure_restores_prior_capability(self):
        self.equivalent(test_context_db.SCHEMA + """
bool first(int id) { return id == 17 }
bool second(int id) { return id == 18 }
STYLE limited(store, grant) {
    apply (authority = grant) { return quantity(store, 17) }
}
STYLE value(store, int id) {
    return match quantity(store, id) { ok(n) => n err(Denied _) => -1 none => -2 }
}
one = shop.only(Db.get).restrict(get=first)
two = shop.only(Db.get).restrict(get=second)
apply (authority = one) {
    match limited(shop, two) { err(e) => print(e) }
    print(value(shop, 17), value(shop, 18))
    print(limited(shop, one))
}
print(value(shop, 17), value(shop, 18))
""", "Denied\n3 -1\n3\n3 5\n")

    def test_inline_linear_nested_success_failure_and_transfer(self):
        self.equivalent(test_linear.Linear.transaction + """
STYLE make(int id) { return Transaction(id, "item" + str(id)) }
STYLE move(Transaction t) { return t }
STYLE send(Transaction t, bool bad) {
    local = make(4)
    if unlikely bad { panic("inner") }
    commit(local)
    commit(t)
}
STYLE run(int id) {
    outer = make(5)
    match send(move(make(id)), id == 2) { panic(p) => print("caught", p) }
    commit(outer)
}
peel(1) unroll(2) for i in 1..3 { run(i) }
""", "commit 4 item4\ncommit 1 item1\ncommit 5 item5\n"
     "rollback 4 item4\nrollback 2 item2\ncaught inner\ncommit 5 item5\n"
     "commit 4 item4\ncommit 3 item3\ncommit 5 item5\n")

    def test_inline_cleanup_promotes_panic_before_outer_catch(self):
        self.equivalent(test_linear.Linear.transaction + """
STYLE inner() {
    item = Transaction(2, "inner")
    return err("first")
}
STYLE outer() {
    item = Transaction(3, "outer")
    match inner() {
        panic(p) => print("caught panic", p)
        err(e) => print("caught error", e)
    }
    commit(item)
}
outer()
""", "rollback 2 inner\ncaught panic secondary\ncommit 3 outer\n")

    def test_inline_secondary_failures_preserve_order_and_source_lines(self):
        _, err = self.equivalent(test_linear.Linear.transaction + """
STYLE inner() {
    a = Transaction(2, "first")
    b = Transaction(2, "second")
    panic("primary")
}
STYLE outer() {
    c = Transaction(1, "outer")
    inner()
}
outer()
""", "rollback 2 second\nrollback 2 first\nrollback 1 outer\n", status=1)
        self.assertIn(b"primary", err)
        self.assertEqual(err.count(b"secondary panic"), 1)
        self.assertIn(b"additional cleanup failures", err)

    def test_inline_resources_released_between_calls_and_relocations(self):
        self.source(test_linear.Linear.transaction + """
inline use(int n) {
    item = Transaction(n, "managed-" + str(n))
    if unlikely n == 3 { return err("failed") }
    commit(item)
}
main() {
    apply (alloc = pool(2KiB)) {
        unroll(3) for i in 1..400 {
            match use(i) { err(_) => {} }
        }
    }
}
""")
        expected = "".join(f"{'rollback' if i == 3 else 'commit'} {i} managed-{i}\n" for i in range(1, 401))
        binary = self.work / "main"
        for options in [("-j", "3"), ("-j", "1"), ("--no-cache",)]:
            self.command("build", *options)
            process = subprocess.run([binary], capture_output=True, timeout=10)
            self.assertEqual(process.returncode, 0, process.stderr)
            self.assertEqual(process.stdout.decode(), expected)
            self.assertEqual(process.stderr, b"")

    def test_inline_unmanaged_transfer_and_recovery(self):
        self.equivalent("""
linear(close, fail=cancel) struct Ticket { int id }
STYLE close(Ticket t) { data = destruct t; print("close", data.0) }
cancel(Ticket t) { data = destruct t; match print("cancel", data.0) { err(_) => {} } }
STYLE finish(Ticket t, bool reject) {
    if reject { return err("failed") }
    close(t)
}
STYLE run(int n) {
    parent = Ticket(100 + n)
    match finish(Ticket(n), n == 2) { err(e) => print(e) }
    close(parent)
}
for i in 1..3 { run(i) }
""", "close 1\nclose 101\ncancel 2\nfailed\nclose 102\nclose 3\nclose 103\n")

    def test_nested_failure_paths_match_separate_frames(self):
        rng = random.Random(710842)
        for trial in range(5):
            levels = [test_linear.Linear.transaction]
            for j in range(5):
                scope = "apply (alloc = arena) {" if j % 2 else ""
                end = "}" if scope else ""
                child = f"layer{j - 1}(n + {rng.randrange(5)})" if j else "n"
                levels.append(f"""
STYLE layer{j}(int n) {{
    {scope}
    item = Transaction((n + {rng.randrange(5)}) % 5, "layer{j}-" + str(n))
    if unlikely n % 17 == {rng.randrange(17)} {{ return err("error") }}
    if n % 13 == {rng.randrange(13)} {{ return none }}
    before = {child}
    if n % 11 == {rng.randrange(11)} {{ panic("panic") }}
    commit(item)
    return before + n
    {end}
}}
""")
            levels.append("""
STYLE run(int n) {
    item = Transaction(n, "outer")
    match layer4(n) {
        ok(v) => print("value", v)
        none => print("none")
        err(e) => print("err", e)
        panic(e) => print("panic", e)
    }
    commit(item)
}
peel(2) unroll(3) for n in 0..99 { run(n) }
""")
            with self.subTest(trial=trial):
                output, _ = self.equivalent("\n".join(levels))
                self.assertIn(b"rollback", output)
                self.assertIn(b"panic secondary", output)
                self.assertEqual(output.count(b" outer\n"), 100)

    def test_inline_does_not_weaken_lifetimes_or_budgets(self):
        for source, error in [
            (test_linear.Linear.handle + "inline bad() { h = Handle(1) }\nbad()", "not ended"),
            (test_linear.Linear.handle + "inline bad() { h = Handle(1); close(h); close(h) }\nbad()", "moved"),
            ("inline bad() { apply (alloc = arena) { return [1,2,3] } }\nprint(bad())", "cannot outlive"),
            ("inline bad() heap(32) { return [1,2,3] }", "resource limit"),
            ("inline bad() stack(128) { return 42 }", "resource limit"),
        ]:
            with self.subTest(source=source):
                self.reject(source, error)
