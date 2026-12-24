import re

from support import CompilerCase


class Dependencies(CompilerCase):
    def test_deep_reversed_call_chain(self):
        depth = 1400
        program = ['f0() { print(1); return 1 }']
        for i in range(1, depth):
            program.append(f"f{i}() {{ return f{i - 1}() }}")
        program.append(f"main() {{ f{depth - 1}() }}")
        self.source("\n".join(program))
        self.command("check", "-Werror", "--no-cache", "-j1")
        self.command("check", "-Werror", "--no-cache", "-j4")
        self.command("check", "--require-algebraic-result", "--no-cache", "-j1")
        self.command("check", "--require-algebraic-result", "--no-cache", "-j4")
        self.stack(depth)
        program[0] = 'f0() { return 1 }'
        self.source("\n".join(program))
        self.assertIn(b"unused result", self.command("check", status=1).stderr)

    def test_closed_scalar_summary_orders_forward_dependencies_without_type_depth_fallback(self):
        depth = 110
        program = ["f0(int x) { return x }"] + [
            f"f{i}(int x) {{ return f{i - 1}(x) }}" for i in range(1, depth)
        ]
        self.source("\n".join(reversed(program)) + f"\nprint(f{depth - 1}(37))")
        self.assertEqual(self.command("run", "--require-algebraic-result", "--no-cache").stdout, b"37\n")
        report = self.command("lower", "--inference-all").stdout
        self.assertEqual(report.count(b"algebraic result int"), depth)
        self.assertNotIn(b"checked result", report)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def stack(self, depth):
        report = self.command("stack").stdout
        bounds = {int(n): (int(frame), int(peak))
                  for n, frame, peak in re.findall(rb"^f(\d+): frame (\d+) bytes, peak (\d+) bytes", report, re.M)}
        self.assertEqual(len(bounds), depth)
        peak = 0
        for i in range(depth):
            frame, actual = bounds[i]
            peak += frame
            self.assertEqual(peak, actual)

    def test_diamond_counts_maximum_path_and_repeated_calls(self):
        self.source("""
leaf() { return 1 }
left() { return leaf() }
longer() { return left() }
top() { _ = left(); _ = longer(); _ = longer(); return leaf() }
main() { print(top()) }
""")
        report = self.command("stack").stdout
        bounds = {name: (int(frame), int(peak)) for name, frame, peak in
                  re.findall(rb"^(\w+): frame (\d+) bytes, peak (\d+) bytes", report, re.M)}
        self.assertEqual(bounds[b"top"][1], sum(bounds[name][0] for name in [b"leaf", b"left", b"longer", b"top"]))

    def test_recursive_effects_reach_every_cycle_member(self):
        source = """
int panic err even(int n) {
    if n == 0 { print("even"); return 0 }
    return odd(n - 1)
}
int panic err odd(int n) {
    if n == 0 { return 0 }
    return even(n - 1)
}
main() { odd(3) }
"""
        self.output(source, "even\n")
        self.assertIn(b"peak unknown", self.command("stack").stdout)
        self.reject(source.replace("int panic err odd", "effects(panic) int panic err odd"),
                    "effect 'io.write' via 'even'")

    def test_handled_failure_stops_propagation(self):
        self.output("""
bad(int x) { return floordiv(7, x) }
forward(int x) { return bad(x) }
pure recover(int x) {
    return match forward(x) {
        ok(v) => v
        panic(_) => 0
    }
}
print(recover(0), recover(7))
""", "0 1\n")

    def test_heap_and_cleanup_obligations_propagate_to_ancestors(self):
        self.reject("""
make() { return [1, 2] }
middle() { return make() }
outer() heap(0, static) { return middle() }
""", "heap bound of 16 bytes in 'outer' exceeds heap(0, static)")
        self.reject("""
linear(close) struct Item { int id }
close(Item h) { _ = destruct h }
leaf() { close(Item(1)) }
mid() { leaf() }
outer() stack(512) { mid() }
""", "enough stack")

    def test_indirect_duplicates_and_cleanup_effects(self):
        self.output("""
dyn class Base { value() { print(9); return 0 } }
class A extends Base {}
class B extends Base {}
call(dyn Base b) { b.value() }
call(B())
""", "9\n")
        self.reject("""
linear(close, fail=failed) struct Item { int id }
close(Item h) { _ = destruct h }
failed(Item h) { _ = destruct h; match print(1) { err(_) => {} } }
pure work(bool fail) {
    x = Item(1)
    if fail { return err("failed") }
    close(x)
}
""", "effect 'io.write'")
