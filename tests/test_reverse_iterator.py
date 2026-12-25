from support import CompilerCase


class ReverseIteratorTests(CompilerCase):
    def test_direct_iteration_and_comprehension(self):
        self.output('''
noinline print_back(list(int) xs, int lo, int hi) {
    for x in xs[lo:hi].reverse_iter() { print(x) }
    print([x * 2 for x in xs.reverse_iter()])
    print(xs)
}
print_back([1,2,3,4,5], 1, 4)
list(int) none_here = []
for x in none_here.reverse_iter() { print(x) }
''', "4\n3\n2\n[10, 8, 6, 4, 2]\n[1, 2, 3, 4, 5]\n")

    def test_materialization_and_reduction(self):
        self.output("""
flip(xs) { return list(xs.reverse_iter()) }
total(xs) { return sum(xs.reverse_iter()) }
print(flip([1,2,3]), total([1,2,3]), list("ab".reverse_iter()))
""", "[3, 2, 1] 6 [98, 97]\n")

    def test_string_units(self):
        self.output('''
noinline bytes(str text) {
    for unit in text.reverse_iter() { print(unit) }
}
noinline wide(utf16 text) {
    for unit in text.reverse_iter() { print(unit) }
}
bytes("ab")
wide("A😀")
''', "98\n97\n56832\n55357\n65\n")

    def test_empty_single_break_continue_and_local_binding(self):
        self.output('''
list(int) empty = []
for x in empty.reverse_iter() { print(99) }
values = [1,2,3,4,5]
for x in values.reverse_iter() {
    if x == 4 { continue }
    if x == 2 { break }
    x += 10
    print(x)
}
for x in [8].reverse_iter() { print(x) }
print(values)
''', "15\n13\n8\n[1, 2, 3, 4, 5]\n")

    def test_stored_next_and_resume(self):
        self.output('''
xs = [1,2,3,4,5]
a = xs[1:4].reverse_iter()
b = xs.reverse_iter()
print(a.next() ?? -1, b.next() ?? -1)
for x in a { print(x); break }
print(a.next() ?? -1, a.next() ?? -1)
for x in b { print(x) }
print(b.next() ?? -1)
print(xs)
''', "4 5\n3\n2 -1\n4\n3\n2\n1\n-1\n[1, 2, 3, 4, 5]\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_slice>",listing)

    def test_stored_snapshot(self):
        self.output('''
xs = [1,2,3]
it = xs.reverse_iter()
xs[2] = 99
print(it.next() ?? -1, xs)
''', "3 [1, 2, 99]\n")

    def test_stored_slice_reverse_snapshot_survives_source_mutation(self):
        self.output("""
xs=[1,2,3,4,5]
saved=xs[1:4]
explicit=copy(saved)
r=saved.reverse_iter()
xs[2]=99
print(r.next() ?? -1,r.next() ?? -1,r.next() ?? -1,r.next() ?? -1)
print(explicit.reversed(),xs,saved)
""","4 3 2 -1\n[4, 3, 2] [1, 2, 99, 4, 5] [2, 3, 4]\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_drop_slice>",listing)

    def test_arguments_and_invalid_receiver(self):
        self.reject('for x in [1,2].reverse_iter(1) { print(x) }', "reverse_iter expects no arguments")
        self.reject('for x in 7.reverse_iter() { print(x) }', "reverse_iter requires a list or string")

    def test_heap_free_borrowed_iteration_and_fixed_arrays(self):
        self.source('''
noinline walk(list(int) xs) heap(0) {
    int64 total = 0
    for x in xs[1:].reverse_iter() { total += x }
    return total
}
noinline read(str s) heap(0) {
    it = s.reverse_iter()
    return it.next() ?? 0
}
int a[4] = [1,2,3,4]
print(walk(a), read("abc"))
''')
        assembly = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_reverse", assembly)
        self.assertNotIn(b"<rt_clone", assembly)
        self.assertEqual(self.command("run").stdout, b"9 99\n")

    def test_principal_next(self):
        self.source('''
pull(xs) { it = xs.reverse_iter(); return it.next() ?? -1 }
''')
        report = self.command("lower", "--principal", "pull").stdout
        self.assertIn(b"iterable(", report)
        self.assertNotIn(b"method next", report)

    def test_tuple_yields_are_local_values(self):
        self.output('''
pairs = [(1, "a"), (2, "b")]
for n, label in pairs.reverse_iter() {
    n += 10
    print(n, label)
}
print(pairs)
''', "12 b\n11 a\n[(1, a), (2, b)]\n")


from test_native_cross import CrossCase


class ReverseIteratorCrossTests(CrossCase):
    def test_reverse_text_without_heap(self):
        self.output('''
noinline raw(str text) {
    for unit in text.reverse_iter() { print(unit) }
}
noinline units(utf16 text) {
    for unit in text.reverse_iter() { print(unit) }
}
raw("abc")
units("A😀")
''', "99\n98\n97\n56832\n55357\n65\n")
