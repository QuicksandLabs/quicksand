from support import CompilerCase


COUNTDOWN = """
countdown(int n) {
    mut i = n
    while (i > 0) {
        perform Yield(i)
        i -= 1
    }
}
"""


class GeneratorFunctions(CompilerCase):
    def test_for_loop_handles_yield_from_a_named_function(self):
        self.output("""
evens(list(int) nums) {
    for x in nums { if (x % 2 == 0) { perform Yield(x) } }
}
for v in evens([1, 2, 3, 4, 6, 7]) { print(v) }
""", "2\n4\n6\n")

    def test_break_continue_and_return_leave_the_right_frame(self):
        self.output(COUNTDOWN + """
opening(int n) {
    for i in 0..n {
        if (i == 2) { return }
        perform Yield(i)
    }
}
int first_below(int n, int limit) {
    for x in countdown(n) { if (x < limit) { return x } }
    return -1
}
mut total = 0
for x in countdown(5) {
    if (x == 4) { continue }
    if (x == 1) { break }
    total += x
}
print(total)
for x in opening(10) { print(x) }
print(first_below(6, 3), first_below(2, 0))
""", "10\n0\n1\n2 -1\n")

    def test_several_yields_tuples_strings_and_nested_generators(self):
        self.output(COUNTDOWN + """
pairs(int n) {
    for i in 0..n { perform Yield((i, i * i)) }
}
words(str prefix) {
    let first = prefix + "-one"
    perform Yield(first)
    perform Yield(prefix + "-two")
}
doubled(int n) {
    for x in countdown(n) { perform Yield(x * 2) }
}
for a, b in pairs(2) { print(a, b) }
for w in words("w") { print(w) }
for d in doubled(3) { print(d) }
""", "0 0\n1 1\n2 4\nw-one\nw-two\n6\n4\n2\n")

    def test_generator_bodies_see_installed_handlers(self):
        self.output("""
class Scale {
    handle { Ask(x), k => k(x * 10) }
}
scaled(int n) {
    for i in 1..n { perform Yield(perform Ask(i)) }
}
apply (scale = Scale()) {
    for v in scaled(3) { print(v) }
}
""", "10\n20\n30\n")

    def test_generator_loops_are_inlined(self):
        self.source(COUNTDOWN + """
noinline int panic(IntegerOverflow) total(int n) {
    mut sum = 0
    for x in countdown(n) { sum += x }
    return sum
}
print(total(4))
""")
        self.assertEqual(self.command("run").stdout, b"10\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<countdown>", listing)

    def test_generator_function_errors(self):
        self.reject("gen() {\n    perform Yield(1)\n    perform Yield(\"two\")\n}\nfor x in gen() { print(x) }\n",
                    "cannot convert str to int")
        self.reject("gen() { perform Yield(1) }\ngen()\n", "no enclosing handler accepts 'Yield'")
        self.reject("gen(int n) { perform Yield(n) }\nfor x in gen(1, 2) { print(x) }\n", "'gen' takes 1 argument")
        self.reject("gen() { perform Yield(1, 2) }\nfor x in gen() { print(x) }\n",
                    "a generator yields exactly one value")
        self.reject("gen() {\n    perform Yield(1)\n    return 3\n}\nfor x in gen() { print(x) }\n",
                    "returns no value")
        self.reject("rec(int n) {\n    perform Yield(n)\n    for x in rec(n - 1) { perform Yield(x) }\n}\n"
                    "for x in rec(3) { print(x) }\n", "a generator function that drives itself recursively")
        self.reject("gen() {\n    spawn work()\n    perform Yield(1)\n}\nwork() { print(1) }\n"
                    "for x in gen() { print(x) }\n", "inside a generator function driven by a for loop")
