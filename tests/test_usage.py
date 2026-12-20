from support import CompilerCase


class Results(CompilerCase):
    def test_proved_builtin_panic_does_not_hide_unused_result(self):
        self.reject("""
divide(int n) {
    if n == 0 { return }
    floordiv(7, n)
}
divide(int.parse(read_line(stdin)))
""", "unused result")
        self.fails("n = 0\nfloordiv(7, n)", "DivisionByZero")

    def test_pure_result_requires_explicit_discard(self):
        for program in [
            'name = " space "\nname.strip()',
            '"item".len()',
            '"text".startswith("te")',
            'int.parse("invalid")',
            '[1, 2].index(3)',
            'parse(str x) { return int.parse(x) }\nparse("41")',
            'copy(4)',
            'popcount(13)',
            'floordiv(10, 2)',
            'dataclass Pair { int a; int b }\nPair(1, 2)',
            'class Object { get() { return 5 } }\nObject().get()',
            'id(x) { return x }\nid(3)',
            'pure id(int x) { return x }\nid(5)',
            'effects(io.write) id(int x) { return x }\nid(1)',
            'inner() { return 4 }\nouter() { return inner() }\nouter()',
            'arg() { print(1); return 3 }\nid(int x) { return x }\nid(arg())',
            'id(x) { return x }\nid([1, 2, 3])',
            'apply (rand = () { return 1 }) { rand() }',
        ]:
            with self.subTest(program=program):
                self.reject(program, "unused result of effect-free call")

    def test_explicit_discard_preserves_evaluation_and_failure(self):
        self.output("""
arg() { print(1); return 3 }
id(int x) { return x }
_ = id(arg())
_ = " text ".strip()
_ = int.parse("41")
xs = [1, 2, 3]
xs.pop()
xs.remove(0)
print(xs)
""", "1\n[2]\n")
        self.fails('_ = int.parse("bad")', "InvalidInteger", "err")
        self.reject("""
linear(close) struct Handle { int id }
close(Handle h) { _ = destruct h }
_ = Handle(1)
""", "cannot discard a linear value")

    def test_effects_include_transitive_and_dynamic_calls(self):
        self.output("""
dyn class Base { answer() { return 0 } }
class Item extends Base { answer() { print("method"); return 1 } }
call(dyn Base x) { x.answer() }
leaf() { print("leaf"); return 2 }
mid() { return leaf() }
outer() { return mid() }
call(Item())
outer()
""", "method\nleaf\n")
        self.reject("""
dyn class Base { answer() { return 0 } }
class Item extends Base { answer() { return 1 } }
call(dyn Base x) { x.answer() }
call(Item())
""", "unused result")

    def test_incremental_discard_uses_current_callee_effects(self):
        source = 'f() { print("effect"); return 1 }\ng() { f() }\nmain() { g() }'
        self.source(source)
        self.command("build")
        previous = (self.work / "main").read_bytes()
        self.source(source.replace('print("effect"); ', ''))
        failed = self.command("build", status=1)
        self.assertIn(b"unused result", failed.stderr)
        self.assertEqual(failed.stderr, self.command("build", "--no-cache", status=1).stderr)
        self.assertEqual(previous, (self.work / "main").read_bytes())


class Warnings(CompilerCase):
    def warnings(self, *args, status=0):
        return [line.split(b"warning: ")[1] for line in self.command(*args, status=status).stderr.splitlines()
                if b"warning: " in line]

    def test_graph_and_local_warnings(self):
        self.source("""#import <math>
dead(int x) { return x }
unused_generic(x) { return x }
class Row { value() { return 3 } }
twice(x) { local = 4; return x }
main() {
    let UNREAD = 12
    mut unchanged = 41
    mut changed = 9
    changed += 1
    mut xs = [1, 2]
    xs.pop()
    print(twice(unchanged), twice("ok"), changed)
}
""")
        expected = [
            b"unused import 'math'", b"unused function 'dead'", b"unused function 'unused_generic'",
            b"unused method 'value'", b"unused variable 'local'", b"unused variable 'UNREAD'",
            b"mutable binding 'unchanged' is never reassigned",
        ]
        for command in ["build", "lint", "check", "test"]:
            with self.subTest(command=command):
                self.assertEqual(self.warnings(command, "--no-cache", "-Werror", status=1), expected)
                self.assertFalse((self.work / "main").exists())
        self.assertEqual(self.warnings("build"), expected)
        cached = self.command("build", "-Werror", "-j1", status=1)
        cold = self.command("build", "-Werror", "-j4", "--no-cache", status=1)
        self.assertEqual(cached.stderr, cold.stderr)
        self.assertIn(b"warnings treated as errors", cached.stderr)

    def test_mutations_in_fields_elements_and_tuples(self):
        self.source("""
dataclass Item { int count }
main() {
    mut item = Item(1)
    mut nums = [1, 2]
    mut a, b = 2, 3
    a = 4
    item.count = a
    nums[1] = b
    print(nums, item)
}
""")
        self.assertEqual(self.warnings("lint"), [b"mutable binding 'b' is never reassigned"])

    def test_panic_arms_use_final_failure_sets(self):
        self.source("""divide(int x) { return floordiv(7, x) }
main() {
    match 7 { panic(_) => {} }
    match divide(int.parse(read_line(stdin))) {
        panic(OutOfBounds _) => {}
        panic(DivisionByZero _) => {}
        panic(_) => {}
    }
}
""")
        first = self.command("build").stderr
        self.assertIn(b"main.q:3:", first)
        self.assertIn(b"main.q:5:", first)
        self.assertIn(b"main.q:7:", first)
        self.assertEqual(first.count(b"panic arm can never run"), 3)
        self.assertEqual(first, self.command("build").stderr)
        self.assertEqual(first, self.command("build", "--no-cache").stderr)
        self.assertEqual(self.warnings("lint"), [b"panic arm can never run"] * 3)

    def test_nested_handler_and_specialization_reachability(self):
        self.source("""
twice(x) { return match x + x { ok(v) => v panic(_) => x } }
recover(int x) {
    return match (match floordiv(7, x) { ok(v) => v panic(OutOfBounds _) => 9 }) {
        ok(v) => v
        panic(DivisionByZero _) => 5
    }
}
main() { print(twice(1.2), twice(2147483647), recover(0)) }
""")
        result = self.command("run")
        self.assertEqual(result.stdout, b"2.4 2147483647 5\n")
        self.assertEqual(result.stderr.count(b"panic arm can never run"), 1)
        self.assertIn(b"main.q:4:", result.stderr)

    def test_changed_callee_rebuilds_panic_warnings(self):
        source = """f(int n) { return n }
main() { match f(int.parse(read_line(stdin))) { ok(x) => print(x) panic(_) => {} } }
"""
        self.source(source)
        self.assertEqual(self.warnings("build"), [b"panic arm can never run"])
        self.source(source.replace("return n", "return n + 1"))
        self.command("build", "-Werror")
        self.source(source)
        hot = self.command("build", "-Werror", status=1)
        self.assertEqual(hot.stderr, self.command("build", "-Werror", "--no-cache", status=1).stderr)

    def test_test_roots_and_retention(self):
        (self.work / "helper.q").write_text("""
unused_in_lib() { print("retained-library-function") }
answer() { return 42 }
""")
        self.source("""#from "helper.q" import answer
unused_here() { print("retained-root-function") }
helper() { return 7 }
test "works" { assert helper() == 7; print("only-in-test") }
main() { print(answer()) }
""")
        self.assertEqual(self.warnings("build"), [
            b"unused function 'unused_in_lib'", b"unused function 'unused_here'",
        ])
        image = (self.work / "main").read_bytes()
        self.assertIn(b"retained-library-function", image)
        self.assertIn(b"retained-root-function", image)
        self.assertNotIn(b"only-in-test", image)
        self.assertNotIn(b"unused_here", self.command("lower").stdout)
        self.assertIn(b"only-in-test", self.command("test").stdout)

    def test_used_imports_across_types_providers_and_intrinsics(self):
        (self.work / "a.q").write_text('dataclass Row { int n }\nnext() { return 4 }')
        self.source("""#from "a.q" import Row, next
#from <stdio> import print, stdin, read_line
#from <stdlib> import lwmalloc
#import <math> as number
apply (alloc = lwmalloc, rand = next)
main() {
    print(Row(rand()), number.popcount(7), read_line(stdin))
}
""")
        self.command("lint", "-Werror")

    def test_unused_rebuilt_after_edited_caller_and_moved_site(self):
        source = """#from <stdio> import print
foo() { print("used") }
bar() { let unused = 9; return 2 }
main() { foo(); print(bar()) }
"""
        self.source(source)
        self.assertEqual(self.warnings("build"), [b"unused variable 'unused'"])
        self.source("\n\n" + source.replace("foo(); print(bar())", "_ = bar()"))
        log = self.command("build", "--timings").stderr
        self.assertIn(b"reused syntax 2   checked 2", log)
        self.assertIn(b"main.q:5:", log)
        self.assertEqual(self.warnings("build"), [b"unused function 'foo'", b"unused variable 'unused'"])
        self.assertEqual(self.command("build").stderr, self.command("build", "--no-cache").stderr)
        self.source(source.replace('print("used")', '').replace('foo(); print(bar())', '_ = bar()'))
        self.assertEqual(self.warnings("build"), [
            b"unused import 'print'", b"unused function 'foo'", b"unused variable 'unused'",
        ])

    def test_import_usage_across_multiple_bitmap_bytes(self):
        names = [f"f{n}" for n in range(21)]
        (self.work / "helper.q").write_text("\n".join(f"{f}() {{ return 7 }}" for f in names))
        source = '#from "helper.q" import ' + ', '.join(names) + '\n'
        source += 'read() { return f0() + f8() + f18() + f20() }\nmain() { print(read()) }'
        self.source(source)
        first = self.warnings("build")
        self.assertEqual([line for line in first if b"unused import" in line], [
            f"unused import 'f{n}'".encode() for n in range(21) if n not in [0, 8, 18, 20]
        ])
        self.source(source + "\n")
        self.assertEqual(self.warnings("build"), first)
        self.assertEqual(self.warnings("build", "--no-cache"), first)
