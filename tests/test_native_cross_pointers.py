import test_links
import test_pointer_rights
import test_pointers
from test_native_cross import CrossCase, TARGETS


class CrossPointers(CrossCase):
    test_aliasing_writes = test_pointers.SafePointers.test_aliasing_writes
    test_word_layout = test_pointers.SafePointers.test_word_layout
    test_recursion_and_inline_calls = test_pointers.SafePointers.test_recursion_and_inline_calls
    test_conditional_return_and_none = test_pointers.SafePointers.test_conditional_return_and_none
    test_return_summary_with_separate_exits = test_pointers.SafePointers.test_return_summary_with_separate_exits
    test_const_aliases_and_live_local_const = test_pointers.SafePointers.test_const_aliases_and_live_local_const
    test_error_path_and_read_only_panic = test_pointers.SafePointers.test_error_path_and_read_only_panic
    test_exclusive_local_last_use = test_pointer_rights.PointerRights.test_exclusive_local_last_use

    def test_nested_restrict_and_nonrestrict_aliases(self):
        self.output(test_pointers.PAIR + test_pointers.SWAP + """
struct Box { int tag; Pair pair; int guard }
Pair *pair(Box *box) { return &box->pair }
int *last(Pair *p) { return &p->y }
adjust(Pair *whole, int *part) {
    before = whole->x
    *part += 10
    whole->y = whole->x - before
}
box = Box(1, Pair(3,7), 11)
swap(&box.pair.x, last(pair(&box)))
print(box.tag, box.pair.x, box.pair.y, box.guard)
adjust(pair(&box), &box.pair.x)
print(box.tag, box.pair.x, box.pair.y, box.guard, last(pair(&box)) == &box.pair.y)
""", "1 7 3 11\n1 17 10 11 true\n")

    def test_mutation_invalidates_known_integer_facts(self):
        self.output("""
generic T
write(T *p, T v) { *p = v }
inspect(int x) {
    p = &x
    before = x
    write(p,2147483647)
    print(before, x, *p)
    match x + 1 { ok(v) => print(v) panic(e) => print(e) }
}
inspect(0)
""", "0 2147483647 2147483647\nIntegerOverflow\n")

    def test_spilled_pointer_targets(self):
        fields = "; ".join(f"int f{i}" for i in range(40))
        groups = "; ".join(f"Group g{i}" for i in range(7))
        values = ", ".join("Group(" + ", ".join(str(i + j) for j in range(40)) + ")"
                           for i in range(0, 280, 40))
        self.output(f"""
struct Group {{ {fields} }}
struct Row {{ {groups} }}
int *last(Row *p) {{ return &p->g6.f39 }}
update(Row *p) {{
    p->g0.f0 += 7
    p->g6.f39 += 11
}}
row = Row({values})
update(&row)
print(row.g0.f0, row.g0.f1, row.g6.f38, row.g6.f39, *last(&row))
""", "7 1 278 290 290\n")

    def test_fixed_array_element_addresses(self):
        self.source("""
noinline inc(int8 *p, int8 x) { *p += x; return *p }
noinline int8 *forward(int8 *p) { return p }
noinline read(const int8 *p) { return *p }
noinline work(int n,int8 x) {
    int8 a[5]=[-1,2,-3,4,5]
    p=&a[n]
    before=read(p)
    after=inc(forward(p),x)
    print(before,after,a[n],a[0],a[1],a[4],p==&a[n],p==&a[3],sizeof(p))
    return after
}
work(2,7)
work(3,-2)
match work(7,1) { ok(v) => print(v) panic(e) => print(e) }
match work(-1,1) { ok(v) => print(v) panic(e) => print(e) }
noinline f64(double *p, double v) { *p = v; return *p }
noinline unsigned_write(uint16 *p,uint16 v) { *p = v; return *p }
noinline bit(bool *p) { *p = !*p; return *p }
noinline other(int n,double value) {
    double a[3]=[1.25,2.5,3.75]
    uint16 b[3]=[1,65535,3]
    bool c[3]=[true,false,true]
    print(f64(&a[n],value),a[0],a[2],unsigned_write(&b[n],513),b[0],b[2],bit(&c[n]),c[0],c[2])
    print(unsigned_write(&b[-1],65500),b[2])
}
other(1,9.5)
""")
        expected = (b"-3 4 4 -1 2 5 true false 8\n4 2 2 -1 2 5 true true 8\n"
                    b"OutOfBounds\nOutOfBounds\n9.5 1.25 3.75 513 1 3 true true true\n65500 65500\n")
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, listing = self.build(target, "--asm", "--no-cache")
                self.assertEqual(self.build(target)[0], image)
                self.expect(target, expected)
                lower = self.command("lower", "--target=" + target).stdout
                self.assertIn(b"one-word native cell address, no projection descriptor", lower)
                self.assertIn(b"direct native cell access", lower)
                self.assertNotIn(b"rt_project", listing)

    def test_fixed_array_borrow_cannot_escape(self):
        self.source("bad(int n) { int a[3]=[1,2,3]; return &a[n] }")
        for target in TARGETS:
            with self.subTest(target=target):
                result = self.command("check", "--target=" + target, status=1)
                self.assertIn(b"cannot return a pointer into local value", result.stderr)

    def reject_storage(self, program):
        self.source(program)
        for target in TARGETS:
            with self.subTest(target=target):
                result = self.command("build", "--target=" + target, status=1)
                self.assertIn(target.encode(), result.stderr)
                self.assertFalse((self.work / "main").exists())

    def test_projected_alias_requires_owned_storage(self):
        self.reject_storage('read(int *p) { return *p }\nxs = [1, 2]\nprint(read(&xs[0]))')

    def test_linked_nodes_require_packed_storage(self):
        self.reject_storage(test_links.NODE + 'a = new Node{1}\nprint(a->val)')
