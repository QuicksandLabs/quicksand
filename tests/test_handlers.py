from support import CompilerCase


STUB = """
class Stub {
    handle {
        Ask(x), k => k(x + 1)
        Note(text), k => {
            print("note", text)
            k()
        }
    }
}
class Doubler {
    handle {
        Ask(x), k => k(x * 2)
    }
}
"""


class Handlers(CompilerCase):
    def test_immediate_arms_resume_with_a_value_or_nothing(self):
        self.output(STUB + """
work(int n) {
    perform Note("working")
    return perform Ask(n) + 100
}
apply (stub = Stub()) { print(work(4)) }
""", "note working\n105\n")

    def test_nearest_handler_that_accepts_the_operation(self):
        self.output(STUB + """
work(int n) {
    perform Note("working")
    return perform Ask(n)
}
apply (stub = Stub()) {
    print(work(4))
    apply (twice = Doubler()) { print(work(4)) }
    print(work(4))
}
""", "note working\n5\nnote working\n8\nnote working\n5\n")
        lowered = self.command("lower").stdout
        self.assertEqual(lowered.count(b" work(int n)"), 2)
        self.assertIn(b"stub=Stub@", lowered)
        self.assertIn(b"twice=Doubler@", lowered)

    def test_arms_compile_to_direct_calls(self):
        self.source(STUB + """
noinline ask(int n) { return perform Ask(n) }
apply (stub = Stub()) { print(ask(4)) }
""")
        self.assertEqual(self.command("run").stdout, b"5\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"call", listing)
        self.assertIn(b"<Stub.Ask>", listing)

    def test_arms_instantiate_for_each_argument_type(self):
        self.output("""
class Echo {
    handle {
        Show(x), k => k(str(x) + "!")
    }
}
apply (echo = Echo()) { print(perform Show(3), perform Show("hi"), perform Show(2.5)) }
""", "3! hi! 2.5!\n")

    def test_handlers_reach_spawned_tasks_and_test_settings(self):
        self.output(STUB + """
#from <sched> import Scheduler
ask(int n) { return perform Ask(n) }
apply (stub = Stub()) {
    apply (sched = Scheduler()) {
        let a = spawn ask(1)
        let b = spawn ask(2)
        print(await a + await b)
    }
}
""", "5\n")
        self.source(STUB + """
ask(int n) { return perform Ask(n) }
test "stubbed" (stub = Stub()) { assert ask(9) == 10 }
""")
        self.command("test")

    def test_unhandled_operations_are_rejected(self):
        self.reject(STUB + "print(perform Ask(1))", "no enclosing handler accepts 'Ask'")
        self.reject(STUB + "apply (stub = Stub()) { print(perform Missing(1)) }",
                    "no enclosing handler accepts 'Missing'")
        self.reject("""
class Loop {
    handle {
        Ask(x), k => k(perform Ask(x))
    }
}
apply (loop = Loop()) { print(perform Ask(1)) }
""", "no enclosing handler accepts 'Ask'")
        self.reject(STUB + "apply (stub = Stub()) { print(perform Ask(1, 2)) }", "'Ask' takes 1 argument here")

    def test_arms_that_do_not_resume_at_once_are_unsupported(self):
        for arm, message in [
            ("Ask(x), k => x", "does not end by resuming"),
            ("Ask(x), k => { print(x) }", "does not end by resuming"),
            ("Ask(x), k => { k(1); k(2) }", "used other than as the arm's final resume"),
            ("Ask(x), k => { if x > 1 { return } k(x) }", "leaving a handler arm without resuming"),
            ("Ask(x), k => k(x, x)", "resumed with at most one value"),
        ]:
            with self.subTest(arm=arm):
                self.reject("class H {\n    handle {\n        " + arm + "\n    }\n}\n"
                            "apply (h = H()) { print(perform Ask(1)) }", message)

    def test_handler_declaration_errors(self):
        self.reject("class H {\n    handle {\n        A(), k => k(1)\n        A(), k => k(2)\n    }\n}\n",
                    "duplicate handler arm 'A'")
        self.reject("class H {\n    int base\n    handle {\n        A(), k => k(base)\n    }\n}\n"
                    "apply (h = H(1)) { print(perform A()) }", "handler state")
        self.reject("apply (foo = 3) { print(1) }", "unknown slot 'foo'")
        self.reject("class Plain { int x }\napply (foo = Plain(1)) { print(1) }", "unknown slot 'foo'")
        self.reject("apply (clock = 3) { print(1) }", "this implementation slot")
        self.reject(STUB + "apply (x.stub = Stub()) { print(1) }", "a named or scoped handler override")

    def test_handlers_from_another_module(self):
        (self.work / "stubs.q").write_text(STUB + "ask(int n) { return perform Ask(n) }\n")
        self.output('#import "stubs.q" as stubs\napply (s = stubs.Stub()) { print(stubs.ask(1)) }', "2\n")
        self.output('#from "stubs.q" import Stub, ask\napply (s = Stub()) { print(ask(2)) }', "3\n")

    def test_arms_run_outside_their_own_handler(self):
        self.output("""
class Outer {
    handle {
        Ask(x), k => k(x * 10)
    }
}
class Wrapper {
    handle {
        Ask(x), k => k(perform Ask(x) + 1)
    }
}
apply (outer = Outer()) {
    apply (wrap = Wrapper()) {
        print(perform Ask(2), perform Ask(perform Ask(1)))
    }
}
""", "21 111\n")
