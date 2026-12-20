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
