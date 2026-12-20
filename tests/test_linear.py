from support import CompilerCase


class Linear(CompilerCase):
    transaction = """
linear(commit, fail=rollback) struct Transaction { int id; str name }
commit(Transaction t) {
    id, name = destruct t
    print("commit", id, name)
}
rollback(Transaction t) {
    id, name = destruct t
    match print("rollback", id, name) { err(_) => {} }
    if id == 2 { panic("secondary") }
}
"""

    handle = """
linear(close) struct Handle { int id }
close(Handle h) { _ = destruct h }
"""

    def test_destruct_one_field_gives_the_value(self):
        self.output("""
linear(close) struct Handle { int id }
linear(finish) struct Note { str text }
close(Handle h) {
    id = destruct h
    print("closed", id, id + 1)
}
finish(Note n) {
    text = destruct n
    print(text.upper(), text.len())
}
close(Handle(3))
finish(Note("bye"))
""", "closed 3 4\nBYE 3\n")
        self.output(self.transaction + "commit(Transaction(1, \"a\"))", "commit 1 a\n")
        self.reject(self.handle.replace("_ = destruct h", "x = destruct h; print(x.0)"), "expected a tuple or record receiver")

    def test_c04(self):
        self.source(self.transaction + """
transfer(bool valid) {
    a = Transaction(1, "a" + "1")
    b = Transaction(2, "b" + "2")
    if !valid { panic("primary" + " panic") }
    commit(a)
    commit(b)
}
transfer(true)
transfer(false)
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"commit 1 a1\ncommit 2 b2\nrollback 2 b2\nrollback 1 a1\n")
        self.assertRegex(result.stderr, rb"^panic at line \d+: primary panic\nsecondary panic at line \d+: secondary\n$")

    def test_preserve_first_secondary(self):
        self.source(self.transaction + """
a = Transaction(2, "first")
b = Transaction(2, "second")
c = Transaction(2, "third")
panic("root")
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"rollback 2 third\nrollback 2 second\nrollback 2 first\n")
        self.assertIn(b"additional cleanup failures", result.stderr)
        self.assertEqual(result.stderr.count(b"secondary panic"), 1)

    def test_cause_and_recovery(self):
        for reason, tag in [('err("oops")', "err"), ("none", "none")]:
            with self.subTest(reason=reason):
                self.source(self.transaction + f't = Transaction(2, "item")\nreturn {reason}')
                result = self.command("run", status=1)
                self.assertEqual(result.stdout, b"rollback 2 item\n")
                self.assertIn(b": secondary\n", result.stderr)
                self.assertIn(f"secondary {tag} at line".encode(), result.stderr)
        self.output(self.transaction + """
fail() { x = Transaction(2, "one"); panic("root") }
match fail() { panic(p) => print("caught", p) }
print("still running")
""", "rollback 2 one\ncaught root\nstill running\n")

    def test_transfers(self):
        self.output(self.transaction + """
make(int x) { return Transaction(x, "new") }
move(Transaction t) { return t }
run(bool first) {
    x = make(3) if first else make(5)
    x = move(x)
    y = x
    commit(y)
}
run(true)
run(false)
commit(move(make(7)))
""", "commit 3 new\ncommit 5 new\ncommit 7 new\n")
        self.output(self.transaction + """
f(int x) { if x < 0 { return none }; return Transaction(x, "normal") }
match f(3) { ok(t) => commit(t) none => {} }
commit(f(-1) ?? Transaction(4, "extra"))
""", "commit 3 normal\ncommit 4 extra\n")

    def test_unended_and_reused(self):
        for code, message in [
            ("x = Handle(1)", "not ended"),
            ("x = Handle(1)\nif false { close(x) }", "not ended"),
            ("x = Handle(1)\nx = Handle(2)\nclose(x)", "overwrite live"),
            ("x = Handle(1)\ny = x\nclose(x)\nclose(y)", "moved value"),
            ("x = Handle(1)\nclose(x)\nclose(x)", "moved value"),
            ("x = Handle(1)\ny = copy(x)", "cannot copy"),
            ("_ = Handle(1)", "cannot discard"),
            ("Handle(1)", "cannot discard"),
            ("x = Handle(1)\n_ = destruct x", "listed destroyer"),
            ("x = Handle(1)\nreturn 5", "not ended"),
            ("foo(Handle h) { return 1 }", "not ended"),
            ("for i in 1..2 { x = Handle(i); break }", "not ended"),
            ("for i in 1..2 { x = Handle(i); continue }", "not ended"),
            ("f(Handle a, Handle b) { close(a); close(b) }\nx = Handle(1)\nf(x, x)", "moved value")
        ]:
            with self.subTest(code=code):
                self.reject(self.handle + code, message)

    def test_explicit_failure_handling(self):
        self.reject(self.handle + 'a = Handle(1)\nprint(1)\nclose(a)', "failure path")
        self.output(self.handle + """
a = Handle(1)
match print(a.id) { err(_) => {} }
close(a)
for i in 1..1000 {
    item = Handle(i)
    if i % 2 == 0 { close(item); continue }
    close(item)
}
""", "1\n")

    def test_failure_destroyer(self):
        self.reject("linear(close) struct A { int n }", "must take A")
        self.reject("linear(fail=end) struct A { int n }\nend(A a, int x) { _ = destruct a }",
                    "exactly one parameter")
        self.reject('linear(fail=end) struct A { int n }\nend(A a) { _ = destruct a; return err("oops") }',
                    "must not propagate err or none")
        self.reject('linear(fail=end) struct A { int n }\nend(A a) { panic("before") }', "not ended")
        self.reject(self.handle + "f(copy Handle h) { close(h) }", "cannot copy")
        self.reject(self.handle + "f() stack(1) { close(Handle(2)) }", "enough stack")

    def test_reacquisition_order(self):
        self.source(self.transaction + """
a = Transaction(1, "early")
b = Transaction(3, "middle")
commit(a)
a = Transaction(4, "late")
panic("fail")
""")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"commit 1 early\nrollback 4 late\nrollback 3 middle\n")
