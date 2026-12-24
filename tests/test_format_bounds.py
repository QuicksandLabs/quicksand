from support import CompilerCase


class InterpolationBounds(CompilerCase):
    def test_all_sites_share_one_stack_target(self):
        self.output("""
show(str key, list(int) values) heap(0, static) {
    print(f"{key} = {values}")
}
int xs[3] = [1, -2, -2147483648]
show("short", xs)
show("a much longer key than before", [7, 8])
show("", [])
""", "short = [1, -2, -2147483648]\na much longer key than before = [7, 8]\n = []\n")
        lower = self.command("lower").stdout
        self.assertEqual(lower.count(b"show(str key, list(int) values)"), 1)
        self.assertIn(b"interpolate, 80 stack bytes", lower)
        self.assertIn(b"rt_format_fixed_plain", self.command("build", "--asm").stdout)

    def test_transitive_return_and_argument_bounds(self):
        self.output("""
cut(str input) { return input[1:] }
print_cut(str text) heap(0, static) {
    print(f"Value: {cut(text)}")
}
forward(str text) { print_cut(text) }
forward("abc")
forward("longer than the previous value")
""", "Value: bc\nValue: onger than the previous value\n")

    def test_known_numeric_widths_and_list_bounds(self):
        self.output("""
work(list(uint64) n, list(double) d, list(bool) flags) heap(0, static) {
    label = f"n={n} d={d} flags={flags}"
    print(label)
}
work([0, 18446744073709551615], [-1.7976931348623157e308], [true, false])
work([], [], [])
""", "n=[0, 18446744073709551615] d=[-1.7976931348623157e+308] flags=[true, false]\nn=[] d=[] flags=[]\n")
        self.assertIn(b"rt_format_fixed", self.command("build", "--asm").stdout)

    def test_local_guard_and_copy_into_static_storage(self):
        self.output("""
show(str name, int n) heap(0, static) {
    str[64] buffer = f"{name} x {n}"
    print(buffer)
}
show("apples", -2147483648)
show("pears", 0)
""", "apples x -2147483648\npears x 0\n")

    def test_view_and_alias_escape_remains_owned(self):
        self.output("""
label(str name) { return f"({name})" }
view(str name) { value = f"[{name}]"; return copy(value[1:]) }
print(label("red"), label("blue"), view("red"), view("blue"))
""", "(red) (blue) red] blue]\n")
        lower = self.command("lower").stdout
        # Both escaped results must still own their heap storage. The
        # native packet result path proves that ownership statically.
        self.assertEqual(lower.count(b"interpolate using native scalar and byte-span packet"), 2)
        self.assertEqual(lower.count(b"statically unique result owner"),4)
        self.assertNotIn(b"stack bytes",lower)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_format_native_parts_plain>",asm)
        self.assertIn(b"<rt_unique_clone_native_text>",asm)
        self.assertIn(b"<rt_drop_unique_whole_text>",asm)

    def test_element_count_does_not_bound_string_payloads(self):
        self.output("""
show(list(str) words) { print(f"items={words}") }
show(["short", "this one could be much longer"])
""", "items=[short, this one could be much longer]\n")
        self.assertIn(b"interpolate, dynamic allocation", self.command("lower").stdout)

    def test_unknown_input_keeps_the_dynamic_path(self):
        self.source("""
show(text) { print(f"value={text}") }
show(read_line(stdin))
""")
        self.assertEqual(self.command("run", stdin=b"first line\n").stdout, b"value=first line\n")
        self.assertIn(b"interpolate, dynamic allocation", self.command("lower").stdout)

    def test_changed_argument_length_updates_machine_cache(self):
        for n in (1, 9, 88, 433, 512, 6):
            label = "q" * n
            self.source(f"""
show(str label) heap(0, static) {{ print(f"({{label}})") }}
main() {{ show("{label}") }}
""")
            self.command("build", "--timings")
            self.command("build", "--no-cache", "-o", "fresh")
            self.assertEqual((self.work / "fresh").read_bytes(), (self.work / "main").read_bytes())
            self.assertEqual(self.command("run").stdout, f"({label})\n".encode())

    def test_inline_expansion_uses_one_frame_per_interpolation(self):
        self.output("""
inline emit(str a, str b) { print(f"{a}/{b}") }
work() heap(0, static) {
    emit("first", "second")
    emit("third", "fourth")
}
work()
""", "first/second\nthird/fourth\n")

    def test_label_and_list_bounds_guard_unknown_inputs(self):
        self.source("""
show(text, list(int) xs) heap(0, static) {
    if text.len() >= 16 { return }
    if xs.len() < 8 { print(f"{text} = {xs}") }
}
show(read_line(stdin), [i for i in 1..4])
""")
        self.assertEqual(self.command("run", stdin=b"a" * 15 + b"\n").stdout, b"a" * 15 + b" = [1, 2, 3, 4]\n")
        self.assertEqual(self.command("run", stdin=b"a" * 16 + b"\n").stdout, b"")
        self.assertIn(b"interpolate, 128 stack bytes", self.command("lower").stdout)

    def test_bounded_view_and_nested_labels_in_loop(self):
        self.output("""
show(list(int) xs) heap(0, static) {
    for i in 1..3 {
        a = f"{i}: {xs[1:3]}"
        print(f"label: {a}!")
    }
}
show([i for i in 1..5])
""", "label: 1: [2, 3]!\nlabel: 2: [2, 3]!\nlabel: 3: [2, 3]!\n")

    def test_deferred_interpolation_does_not_erase_allocation_handler(self):
        self.output("""
decorate(str label) heap(0) {
    match f"<{label}>" {
        err(e) => print(e)
        ok(x) => print(x)
    }
}
decorate("key")
""", "OutOfMemory\n")

    def test_large_dynamic_length_exceeds_stack_budget(self):
        self.output("""
show(str value) { print(f"label={value}".len()) }
show("a" * 600000)
""", "600006\n")
        self.assertIn(b"interpolate, dynamic allocation", self.command("lower").stdout)

    def test_unproven_bound_uses_heap_without_changing_output(self):
        self.source("""
show(str label) { print(f"item: {label}") }
show("short")
""")
        self.assertIn(b"interpolate, 32 stack bytes", self.command("lower").stdout)
        self.assertIn(b"interpolate, dynamic allocation", self.command("lower", "--proof-budget", "0").stdout)
        self.assertEqual(self.command("run").stdout, self.command("run", "--proof-budget", "0").stdout)

    def test_length_bound_is_invalidated_by_growth(self):
        self.source("""
show(list(int) xs) {
    n = xs.len()
    xs.extend([i for i in 1..50])
    if n < 2 { print(f"items={xs}") }
}
show([0])
""")
        expected = f"items={list(range(51))}\n".encode()
        self.assertEqual(self.command("run").stdout, expected)
        self.assertEqual(self.command("run", "--proof-budget", "0").stdout, expected)

    def test_lengths_narrow_indices_only_while_the_collection_is_unchanged(self):
        self.source("""
show(list(int) xs) {
    if xs.len() >= 3 { print(xs[0], xs[2], xs[-3]) }
}
show([i for i in 1..4])
""")
        self.assertEqual(self.command("run").stdout, b"1 3 2\n")
        self.assertEqual(self.command("lower").stdout.count(b"proved OutOfBounds"), 3)
        for edit in ["xs = []", "_ = xs.pop()", "xs = xs[:0]", "_ = xs.remove(0)"]:
            with self.subTest(edit=edit):
                self.source(f"""
show(list(int) xs) {{
    n = xs.len()
    {edit}
    if n > 0 {{ print(xs[0]) }}
}}
show([9])
""")
                self.assertIn(b"check OutOfBounds", self.command("lower").stdout)
                self.assertIn(b"OutOfBounds", self.command("run", status=1).stderr)

    def test_changed_length_cannot_cross_a_call_as_evidence(self):
        self.fails("""
first(list(int) xs, int count) {
    if count > 0 { return xs[0] }
    return 0
}
caller(list(int) xs) {
    n = xs.len()
    _ = xs.pop()
    return first(xs, n)
}
print(caller([9]))
""", "OutOfBounds")
