from support import CompilerCase


class WaitFree(CompilerCase):
    def test_bounded_atomic_try(self):
        self.output("""
waitfree claim(atomic int *p) {
    while true bound(4) {
        n = p->load()
        if p->cas(n, n + 1) { return n }
    }
}
main() {
    atomic int cell
    print(claim(&cell), claim(&cell), cell.load())
}
""", "0 1 2\n")

    def test_straight_line_machine_operations(self):
        self.source("""
atomic wrap int tickets
waitfree take(atomic wrap int *p) { return p->fetch_add(1) }
print(take(&tickets), take(&tickets))
""")
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"lock xadd", asm)
        self.assertNotIn(b"cmpxchg", asm)
        self.assertEqual(self.command("run").stdout, b"0 1\n")

    def test_unbounded_cas(self):
        self.reject("""
atomic int n
waitfree claim() {
    while true {
        seen = n.load()
        if n.compare_swap(seen, seen + 1) { return true }
    }
}
print(claim())
""", "static loop bound")

    def test_unbounded_generated_retry(self):
        for action in ("add", "fetch_add", "sub", "fetch_sub"):
            with self.subTest(action=action):
                self.reject(f"atomic int n\nwaitfree get() {{ return n.{action}(1) }}\nprint(get())",
                            "checked atomic arithmetic can retry")

    def test_fixed_ranges_and_bound(self):
        self.output("""
waitfree sum_ints() {
    x = 0
    for i in 0..3 { for j in 0..5 { x += i + j } }
    return x
}
bounded(int n) waitfree {
    s = 0
    for i in 0..n bound(10) { s += i }
    return s
}
print(sum_ints(), bounded(3))
""", "96 6\n")

    def test_exceeded_limit_is_preserved(self):
        self.output("""
waitfree count(int n) { v=0; while v<n bound(4) { v++ }; return v }
match count(7) { ok(x) => print(x) panic(e) => print(e) }
""", "LoopBoundExceeded\n")

    def test_static_recursion(self):
        head = "waitfree int panic depth(int x)"
        body = "{ if x <= 0 { return 0 }; return depth(x-1) + 1 }\nprint(depth(3))"
        self.reject(head + body, "static recursion bound")
        self.output(head + " recursion(5) " + body, "3\n")

    def test_rejects_hidden_loop(self):
        self.reject("""
helper(int n) { s=0; while s<n { s++ }; return s }
waitfree go(int x) { return helper(x) }
print(go(6))
""", "static loop bound in 'helper'")

    def test_rejects_allocators_io_and_threads(self):
        for body in ("print(x); return x", "return [x]", "h=thread.start(work, x); return join(h)"):
            with self.subTest(body=body):
                self.reject("work(int x) { return x }\nhelper(int x) { " + body +
                            " }\nwaitfree go(int n) { return helper(n) }\nprint(go(2))", "waitfree cannot bound")

    def test_pure_and_waitfree_are_independent(self):
        self.output("waitfree pure bit(int x) {return x & 1}\nprint(bit(7))", "1\n")
        self.reject("atomic int n\nwaitfree pure read() {return n.load()}\nprint(read())", "thread.atomic")
        self.reject("waitfree waitfree bit(int x) {return x & 1}", "duplicate waitfree")

    def test_cache_retains_bounds(self):
        for literal in ("3", "4"):
            text = f"helper() {{ v=0;for i in 0..{literal} {{ v+=i }};return v }}\n"
            self.source(text + "print(helper())")
            self.command("check")
            self.source(text + "waitfree run_once() {return helper()}\nprint(run_once())")
            for args in (("-j1",), ("-j4",), ("--no-cache",)):
                self.command("check", *args)
        self.source("""
helper() { v=0;while v<8 { v+=1 };return v }
waitfree run_once() {return helper()}
print(run_once())
""")
        for args in (("-j1",), ("-j4",), ("--no-cache",)):
            self.assertIn(b"static loop bound", self.command("check", *args, status=1).stderr)
