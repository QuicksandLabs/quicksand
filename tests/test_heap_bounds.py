from support import CompilerCase


class HeapBounds(CompilerCase):
    def check_boundary(self, source, size, expected):
        program = source.replace("heap()", f"heap({size}, static)")
        self.output(program, expected)
        report = self.command("bounds").stdout
        self.assertIn(f"heap: at most {size} bytes".encode(), report)
        self.assertIn(f"static heap ceiling: {size} bytes".encode(), report)
        self.reject(program.replace(f"heap({size},", f"heap({size - 1},"),
                    f"heap bound of {size} bytes in 'sample' exceeds heap({size - 1}, static)")

    def test_table_storage_growth_and_retention(self):
        for body, size, expected in (
            ('return {1:2,3:4}', 224, "{1: 2, 3: 4}"),
            # Static text keys now return in the native header-pointer column.
            ('return {"a":1,"b":2}', 256, "{a: 1, b: 2}"),
            ('return {1,2,3}', 192, "{1, 2, 3}"),
            ('d = FlatDict(int,int)(); d[1]=9; return d.len()', 192, "1"),
            ('d = {1:2,2:3,3:4,4:5,5:6,6:7,7:8}; d[8]=9; return d.len()', 544, "8"),
            ('d = {1:2,2:3,3:4,4:5,5:6,6:7,7:8,8:9}; return d.len()', 320, "8"),
            ('d = {1:2,2:3}; e = copy(d); d[2]=9; return d[2]+e[2]', 448, "12"),
            ('d = {1:2,2:3}; return d.keys()', 240, "[1, 2]"),
            ('d = {1:2,2:3}; return d.pop(1) ?? -1', 224, "2"),
            ('d = {1,2}; s = {2,3}; return d.union(s)', 576, "{1, 2, 3}"),
            ('d = {1:2,2:3}; d.update({2:4}); return d', 672, "{1: 2, 2: 4}"),
            ('d = {1:[1,2],2:[3]}; return d.values()', 640, "[[1, 2], [3]]"),
            ('d = {i:i for i in 1..15}; return d.len()', 960, "15"),
            ('return {i for i in 1..9 if i<6}', 448, "{1, 2, 3, 4, 5}"),
            ('d={1:2,2:3}; e = copy(d); d.pop(1); return d.len()+e.len()', 448, "3"),
        ):
            with self.subTest(body=body):
                self.check_boundary(f"sample() heap() {{ {body} }}\nprint(sample())", size, expected + "\n")

    def test_native_owned_text_table_result_heap_bounds(self):
        self.check_boundary("""
noinline sample(int n) heap() {
    dict(str,int) d={}
    d[str(n)]=1
    return d
}
print(sample(7))
""",288,"{7: 1}\n")
        self.check_boundary("""
noinline sample(int n) heap() {
    dict(int,str) d={}
    d[1]=str(n)
    return d
}
print(sample(7))
""",288,"{1: 7}\n")

    def test_forward_outcome_joins_keep_table_bounds(self):
        operations = "print(d.pop(2) ?? 0); d[2]=7; " * 4
        self.check_boundary("sample() heap() { d={1:5}; " + operations + "return d.len() }\nprint(sample())",
                            224, "0\n7\n7\n7\n2\n")

    def test_dynamic_table_extent_is_not_proven_static(self):
        self.output("sample() heap(0, static) { return {i:i for i in 3..2} }\nprint(sample())", "{}\n")
        for code in [
            "sample(int n) heap(1024, static) { return {i:i for i in 1..n} }",
            "sample(dict(int,int) d) heap(1024, static) { d[1] = 2; return d }",
        ]:
            self.reject(code, "unknown heap bound in 'sample'")

    def test_array_storage_uses_native_strides_and_allocator_rounding(self):
        for value, size, expected in (
            ("[1, 2]", 16, "[1, 2]"),
            ("[1, 2, 3]", 32, "[1, 2, 3]"),
            ("[true, false, true]", 16, "[true, false, true]"),
            ('["one"]', 64, "[one]"),
            ('["one", "two"]', 96, "[one, two]"),
        ):
            with self.subTest(value=value):
                self.check_boundary(f"sample() heap() {{ return {value} }}\nprint(sample())", size, expected + "\n")

    def test_array_liveness_and_alternative_paths(self):
        self.check_boundary("""
sample(bool choice) heap() {
    if choice { return [1, 2, 3] }
    return [4]
}
print(sample(true))
print(sample(false))
""", 32, "[1, 2, 3]\n[4]\n")

    def test_overlapping_returned_values(self):
        self.check_boundary("""
build(bool choice) {
    if choice { return [1, 2, 3] }
    return [4]
}
sample() heap() { print(build(true), build(false)) }
sample()
""", 64, "[1, 2, 3] [4]\n")

    def test_dead_results_are_reclaimed_before_next_call(self):
        self.check_boundary("""
build(int x) { return [x, x, x] }
sample() heap() {
    for i in 0..3000 { _ = build(i) }
    print(build(2))
}
sample()
""", 32, "[2, 2, 2]\n")

    def test_array_growth_includes_old_block(self):
        self.check_boundary("""
sample() heap() {
    xs = [1, 2]
    xs.append(3)
    return xs
}
print(sample())
""", 48, "[1, 2, 3]\n")

    def test_copy_with_live_slice_preserves_original_storage(self):
        self.check_boundary("""
sample() heap() {
    xs = [1, 2, 3]
    prefix = xs[:2]
    xs.append(4)
    return xs, prefix
}
print(sample())
""", 48, "([1, 2, 3, 4], [1, 2])\n")

    def test_in_place_sort_and_reverse_for_private_list(self):
        self.check_boundary("""
sample() heap() {
    xs = [3, 1, 2]
    xs.reverse()
    xs.sort()
    return xs
}
print(sample())
""", 32, "[1, 2, 3]\n")

    def test_element_storage_includes_retained_strings(self):
        self.check_boundary("""
sample(int x) heap() { return [str(x), str(x)] }
print(sample(9))
""", 160, "[9, 9]\n")

    def test_text_growth_includes_prefix_terminator_and_page_rounding(self):
        self.check_boundary("""
sample() heap() {
    text = "ab"
    text *= 40000
    return text.len()
}
print(sample())
""", 81920, "80000\n")

    def test_wide_text_needs_two_bytes_per_code_unit(self):
        self.check_boundary("""
sample() heap() {
    text = "abcdefgh"
    return utf16(text)
}
print(sample())
""", 48, "abcdefgh\n")

    def test_stdin_explicit_and_default_caps(self):
        self.source("sample() heap(96, static) { return read_line(stdin, max=16) }\nprint(sample())")
        self.assertEqual(self.command("run", stdin=b"x" * 16 + b"\r\n").stdout, b"x" * 16 + b"\n")
        self.assertIn(b"heap: at most 96 bytes", self.command("bounds").stdout)
        self.reject("sample() heap(4096, static) { return read_line(stdin) }", "exceeds heap(4096, static)")

    def test_dynamic_call_checks_every_receiver(self):
        self.check_boundary("""
interface Maker { list(int) err make() }
class A { make() { return [1] } }
class B { make() { return [1, 2, 3] } }
sample(dyn Maker maker) heap() { return maker.make() }
print(sample(A()), sample(B()))
""", 32, "[1] [1, 2, 3]\n")

    def test_packed_borrowed_receivers(self):
        self.check_boundary("""
interface Entry { int value() }
class A { int id; value() { return this.id } }
sample() heap() {
    a = A(7)
    b = A(9)
    list(dyn Entry) items = [a, b]
    return items[0].value(), items[1].value()
}
print(sample())
""", 48, "(7, 9)\n")

    def test_parent_limit_still_applies_to_proved_child(self):
        self.output("""
sample() heap(16, static) { return [1, 2] }
outer() heap(0) { return sample() }
match outer() { ok(_) => print("bad") err(OutOfMemory e) => print(e) }
print(sample())
""", "OutOfMemory\n[1, 2]\n")

    def test_pool_reservation_covers_variable_sized_child(self):
        self.check_boundary("""
sample(int n) heap() {
    apply (alloc = pool(256)) { return [i for i in 1..n].len() }
}
print(sample(3))
match sample(1000) { err(OutOfMemory e) => print(e) }
""", 640, "3\nOutOfMemory\n")

    def test_inherited_pool_rounding_replaces_default_geometry(self):
        source = """
leaf() heap(16, static) { return [1, 2].len() }
relay() { return leaf() }
print(relay())
"""
        self.output(source, "2\n")
        pool = source + "apply (alloc = pool(256)) { print(relay()) }"
        self.reject(pool, "heap bound of 32 bytes in 'leaf'")
        self.output(pool.replace("heap(16", "heap(32"), "2\n2\n")
        self.reject(pool.replace("pool(256)", "arena"), "unknown heap bound in 'leaf'")

    def test_recomputed_cost_at_dependent_override(self):
        source = """
leaf() { return [1, 2].len() }
sample() heap(16, static) { apply decoder (alloc = lwmalloc) { return leaf() } }
print(sample())
"""
        self.output(source, "2\n")
        self.reject(source + "apply (decoder.alloc = pool(256)) { print(sample()) }",
                    "heap bound of 640 bytes in 'sample'")

    def test_counted_loop_output_and_filter(self):
        self.source("""
sample() heap(64, static) { return [i for i in 12..15 if i < 15] }
print(sample())
""")
        report = self.command("bounds").stdout
        self.assertIn(b"output: at most 4 elements", report)
        self.assertIn(b"heap: at most 64 bytes", report)
        self.assertEqual(self.command("run").stdout, b"[12, 13, 14]\n")
        self.output("sample() heap(0, static) { return [i for i in 3..1] }\nprint(sample())", "[]\n")

    def test_counted_loop_input_and_cursor_paths(self):
        for source, expected in (("[1,2,3]", "[1, 2, 3]"), ('["a","b","c"]', "[a, b, c]")):
            with self.subTest(source=source):
                self.output(f"sample() heap(512, static) {{ return [i for i in {source}] }}\nprint(sample())",
                            expected + "\n")
                self.assertIn(b"output: at most 3 elements", self.command("bounds").stdout)

    def test_unknown_growth_and_recursion_fail_closed(self):
        for body in (
            "return [i for i in 0..n]",
            "return [str(i) for i in 0..n]",
            "return copy(xs)",
            "if n == 0 { return [0] } return sample(n - 1, xs)",
            "a = [0]\nfor i in 0..n { a.append(i) }\nreturn a",
        ):
            with self.subTest(body=body):
                self.reject(f"sample(int n, list(int) xs) heap(4096, static) {{ {body} }}",
                            "unknown heap bound in 'sample'")

    def test_cached_callee_summary_updates_after_growth(self):
        text = """
build() { return [i for i in 12..15] }
sample() heap(64, static) { return build() }
print(sample(), 1)
"""
        self.source(text)
        self.assertIn(b"heap: at most 64 bytes", self.command("bounds").stdout)
        self.source(text.replace("(), 1", "(), 2"))
        warm = self.command("bounds", "--timings")
        self.assertIn(b"checked 2", warm.stderr)
        self.assertEqual(warm.stdout, self.command("bounds", "--no-cache").stdout)
        self.source(text.replace("..15", "..100"))
        warm = self.command("bounds", status=1)
        self.assertIn(b"exceeds heap(64, static)", warm.stderr)
        self.assertEqual(warm.stderr, self.command("bounds", "--no-cache", status=1).stderr)

    def test_native_taken_list_charge_returns_or_is_consumed_without_growth(self):
        source="""
noinline edit(list(int) xs) heap(0, static) {
    xs[0]=99
    return xs
}
noinline consume(list(int) xs) heap(0, static) {
    xs[0]=7
    return xs[0]
}
noinline repeated() heap(32, static) {
    total=0
    for i in 1..1000 {
        a=[i,i+1,i+2]
        b=edit(a)
        total+=b[0]
    }
    for i in 1..1000 { total+=consume([i,i+1,i+2]) }
    return total
}
print(repeated())
"""
        self.output(source,"106000\n")
        self.assertIn(b"heap: at most 32 bytes",self.command("bounds").stdout)
        self.reject(source.replace("heap(32, static)","heap(31, static)"),
                    "heap bound of 32 bytes in 'repeated' exceeds heap(31, static)")

    def test_mutating_slice_parameter_charges_copy_at_formation_not_in_callee(self):
        source="""
noinline edit(list(int) xs) heap(0, static) {
    xs[0]=99
    return xs
}
noinline probe() heap(48, static) {
    a=[1,2,3,4,5]
    b=edit(a[1:3])
    return a[1]+b[0]
}
print(probe())
"""
        self.output(source,"101\n")
        report=self.command("bounds").stdout
        self.assertIn(b"heap: at most 48 bytes",report)
        self.assertIn(b"static heap ceiling: 0 bytes",report)
        self.reject(source.replace("heap(48, static)","heap(47, static)"),
                    "heap bound of 48 bytes in 'probe' exceeds heap(47, static)")

    def test_fixed_native_store_has_zero_additional_heap_cost(self):
        self.source("""
noinline sample() heap(0, static) {
    int a[3]=[1,2,3]
    print(a)
    a[0]=99
    return a.sum()
}
print(sample())
""")
        self.assertEqual(self.command("run").stdout,b"[1, 2, 3]\n104\n")
        self.assertIn(b"heap: 0 bytes",self.command("bounds").stdout)
        self.assertIn(b"direct fixed-array store, no copy on write",self.command("lower").stdout)
