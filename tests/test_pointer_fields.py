import json

from support import CompilerCase


REF = """
struct Ref { int *p }
"""

PAIR = """
struct Pair { int *a; int *b }
"""

UNIQUE = """
struct Unique { restrict int *left; int *right }
"""

NESTED = REF + """
struct Nested { Ref selected; Ref spare }
"""

TOUCH = """
touch(int *p) { *p += 1 }
"""


class PointerFields(CompilerCase):
    def test_value_copies_share_pointees(self):
        self.output(REF + """
x = 1
y = 2
r = Ref(&x)
before = r
copy_r = copy(r)
r.p = &y
*r.p += 4
*before.p += 1
*copy_r.p += 2
print(x, y, r.p == &y, before.p == copy_r.p)
""", "4 6 true true\n")

    def test_nested_projection_survives_forwarding(self):
        self.output(NESTED + """
int *pick(Nested n) { return n.selected.p }
Ref relay(Nested n) { return Ref(pick(n)) }
x = 5
y = 7
r = Nested(Ref(&x), Ref(&y))
*relay(r).p = 12
r.selected = r.spare
*pick(r) += 4
print(x, y)
""", "12 11\n")

    def test_nested_record_pointer_offsets(self):
        self.output(REF + """
struct Item { int x; int y }
struct Handle { Item *p }
Ref pick(Handle h) { return Ref(&h.p->y) }
item = Item(4, 7)
h = Handle(&item)
r = pick(h)
*r.p += 3
print(item, r.p == &item.y, r.p != &item.x)
""", "Item(x=4, y=10) true true\n")

    def test_generic_pointer_field(self):
        self.output("""
generic T
struct Holder { T *p }
generic T
T *pick(Holder(T) h) { return h.p }
generic T
T pass(T x) { return x }
x = 5
double y = 8.25
a = Holder(&x)
b = Holder(&y)
*pick(pass(a)) += 3
*pick(pass(b)) += 0.5
print(x, y)
""", "8 8.75\n")

    def test_pointer_fields_in_class_methods(self):
        self.output("""
class Handle {
    int *p
    int *get() { return p }
    grow() { *p += 1 }
}
x = 4
h = Handle(&x)
h.grow()
*h.get() += 2
print(x)
""", "7\n")

    def test_const_field_read_and_local_rebind(self):
        self.output("""
struct Read { const int *p }
x = 4
y = 9
r = Read(&x)
x += 2
print(*r.p)
r.p = &y
print(*r.p)
""", "6\n9\n")

    def test_const_field_rejects_writes(self):
        for action, reason in (
            ("*r.p = 3", "const pointer"),
            ("int *p = r.p", "cannot convert"),
            ("touch(r.p)", "cannot convert"),
        ):
            with self.subTest(action=action):
                self.reject(TOUCH + "struct Read{const int *p}\nx=4\nr=Read(&x)\n" + action, reason)

    def test_aliased_fields_are_writable(self):
        self.output(PAIR + """
alter(Pair refs) { *refs.a = 11; *refs.b += *refs.a }
x = 7
alter(Pair(&x, &x))
print(x)
""", "22\n")

    def test_field_const_and_restrict_across_arguments(self):
        for qualifier in ("restrict", "const"):
            with self.subTest(qualifier=qualifier):
                self.reject(REF + f"""
change(Ref target, {qualifier} int *other) {{ *target.p = 5; print(*other) }}
x = 2
change(Ref(&x), &x)
""", "cannot prove 'target.p' and 'other' disjoint")

    def test_restrict_field_applies_only_to_same_record(self):
        self.output(UNIQUE + """
move(Unique pair, int *extra) { *pair.left += *pair.right; *extra += 1 }
x = 1
y = 4
move(Unique(&x, &y), &x)
print(x, y)
""", "6 4\n")

    def test_restrict_at_construction_and_reassignment(self):
        for action in ("r=Unique(&x,&x)", "r.left=&y", "r.right=&x"):
            with self.subTest(action=action):
                self.reject(UNIQUE + "x=1\ny=4\nr=Unique(&x,&y)\n" + action,
                            "cannot prove fields 'left' and 'right' disjoint")

    def test_restrict_tuple_swap_uses_final_state(self):
        self.output(UNIQUE + """
x = 1
y = 4
r = Unique(&x, &y)
r.left, r.right = r.right, r.left
*r.left += 1
print(x, y, *r.right)
""", "1 5 1\n")

    def test_restrict_assignment_via_tuple_rejects_alias(self):
        self.reject(UNIQUE + """
x = 1
y = 4
r = Unique(&x, &y)
r.left, r.right = &y, &y
""", "cannot prove fields")

    def test_restrict_proof_survives_argument_snapshots(self):
        self.output(UNIQUE + """
check(int *x, int *y) {
    assert disjoint(x, y)
    refs = Unique(x, y)
    *refs.left += *refs.right
}
a = 5
b = 9
check(&a, &b)
print(a)
""", "14\n")

    def test_restrict_fields_do_not_prove_disjointness_to_other_parameters(self):
        self.reject(UNIQUE + """
use(restrict int *a, int *b) { *a = *b }
assign(Unique x, int *y) { use(x.left, y) }
""", "cannot prove")

    def test_conditional_field_rebinding(self):
        self.output(REF + """
choose(int *a, int *b, bool yes) {
    r = Ref(a)
    if yes { r.p = b }
    *r.p += 1
}
x = 3
y = 5
choose(&x, &y, false)
choose(&x, &y, true)
print(x, y)
""", "4 6\n")

    def test_conditional_escape(self):
        self.reject(REF + """
x = 1
r = Ref(&x)
if x > 0 { y = 2; r.p = &y }
print(*r.p)
""", "pointer outlives borrowed value")

    def test_returning_local_pointer_in_a_record(self):
        cases = (
            "Ref bad(){ x=1; return Ref(&x) }",
            "Nested bad(int *p){ x=1; return Nested(Ref(p),Ref(&x)) }",
            "Ref bad(bool choose, int *p){ x=1; return Ref(&x) if choose else Ref(p) }",
            "Ref bad(Ref r){ x=1; r.p=&x; return r }",
            "bad(){ x=1; return &x, 2 }",
        )
        for source in cases:
            with self.subTest(source=source):
                self.reject(NESTED + source, "cannot return a pointer into local value")

    def test_alias_after_payload_replacement(self):
        self.reject(REF + TOUCH + """
union Item { A(int x); B() }
u = A(2)
match u {
    A(x) => {
        r = Ref(&x)
        u = B()
        touch(r.p)
    }
    _ => {}
}
""", "variant payload may have changed")

    def test_payload_field_last_use(self):
        self.output(REF + """
union Item { A(int x); B() }
change(Ref r) { *r.p += 2 }
u = A(2)
match u {
    A(x) => {
        r = Ref(&x)
        change(r)
        print(x)
        u = B()
    }
    _ => {}
}
print(u)
""", "4\nB()\n")

    def test_pointer_write_rejects_pure_bound(self):
        self.reject(REF + "pure change(Ref r){ *r.p += 1 }", "pure bound")

    def test_unproven_repeated_rebinding(self):
        self.reject(REF + """
x = 1
y = 2
r = Ref(&x)
for i in 0..2 { r.p = &y }
print(*r.p)
""", "repeating or exceptional path")

    def test_pointer_fields_block_escaping_containers(self):
        self.reject(REF + "x=1\nxs=[Ref(&x)]", "borrowed")
        self.reject(REF + "union U { A(Ref r); B() }", "borrowed pointer inside a union")

    def test_no_escape_to_worker_or_tail(self):
        for source in (
            "#import <thread>\n" + REF + "read(Ref r){return *r.p}\nx=1\nh=thread.start(read,Ref(&x))\nprint(join(h))",
            "#from <sched> import Scheduler\n" + REF + "read(Ref r){return *r.p}\nx=1\n"
            "apply(sched=Scheduler()){h=spawn read(Ref(&x));print(await h)}",
            REF + "read(Ref r){return *r.p}\nrelay(Ref r){become read(r)}\nx=1\nprint(relay(Ref(&x)))",
        ):
            with self.subTest(source=source):
                self.reject(source, "a borrowed pointer cannot escape")

    def test_worker_private_pointer_fields(self):
        self.output("#import <thread>\n" + REF + """
work(int x) { r = Ref(&x); *r.p += 1; return x }
h = thread.start(work, 8)
print(join(h))
""", "9\n")


class PointerTuples(CompilerCase):
    def test_anonymous_tuple_and_unpack(self):
        self.output("""
x = 2
y = 3
pair = (&x, &y)
a, b = pair
*a = 9
*pair.1 += 2
print(x, y, a == pair.0, b == &y)
""", "9 5 true true\n")

    def test_named_outputs(self):
        self.output("""
(int *first, int *second) reverse(int *x, int *y) {
    first, second = y, x
}
a = 1
b = 2
pair = reverse(&a, &b)
*pair.second += 7
print(a, b, pair.first == &b)
""", "8 2 true\n")

    def test_typed_return_and_spread(self):
        self.output("""
(int *, int *) reverse(int *x, int *y) { return y, x }
update(int *x, int *y) { *x = *y + 1 }
a = 1
b = 6
update(...reverse(&a, &b))
print(a, b)
""", "1 2\n")

    def test_named_return_rejects_local_pointer(self):
        self.reject("""
(int *first, int *second) bad(int *p) {
    x = 1
    first, second = &x, p
}
""", "borrowed value 'x'")


class ProjectedFields(CompilerCase):
    def test_element_pointer_and_identity(self):
        self.output(REF + """
xs = [1, 2, 3]
a = Ref(&xs[1])
b = Ref(&xs[-2])
c = Ref(&xs[0])
*a.p += 4
print(xs, *a.p, a.p == b.p, a.p != c.p)
""", "[1, 6, 3] 6 true true\n")

    def test_rebinding_between_storage_kinds(self):
        self.output(REF + """
xs = [1, 3]
y = 2
a = Ref(&y)
a.p = &xs[0]
*a.p = 7
a.p = &y
xs.append(5)
*a.p = 9
print(xs, y)
""", "[7, 3, 5] 9\n")

    def test_conditional_rebinding_to_different_elements(self):
        self.output(REF + """
change(bool left) {
    xs = [1, 3]
    r = Ref(&xs[0])
    if left { r.p = &xs[1] }
    *r.p = 8
    print(xs)
}
change(false)
change(true)
""", "[8, 3]\n[1, 8]\n")

    def test_mixed_storage_join_is_rejected(self):
        self.reject(REF + """
xs = [1, 3]
y = 2
a = Ref(&y)
if y > 0 { a.p = &xs[0] }
print(*a.p)
""", "indexed and direct pointer fields")

    def test_element_and_local_tuple(self):
        self.output("""
pair(int *a, int *b) { return a, b }
xs = [1, 2]
y = 3
a, b = pair(&xs[0], &y)
*a = 9
*b += 6
print(xs, y)
""", "[9, 2] 9\n")

    def test_nested_calls_and_projected_returns(self):
        self.output(NESTED + """
Ref select_ref(Nested n) { return n.selected }
int *get(Nested n) { return select_ref(n).p }
touch(Nested n) { *get(n) += 2 }
xs = [1, 2]
y = 3
a = Nested(Ref(&xs[1]), Ref(&y))
b = Nested(Ref(&y), Ref(&xs[1]))
touch(a)
touch(b)
print(xs, y, *get(a), *get(b))
""", "[1, 4] 5 4 5\n")

    def test_projection_layout_beyond_first_byte(self):
        self.output(REF + """
struct Large { int a; int b; int c; int d; int e; int f; int g; Ref item }
get(int x, Large r) { *r.item.p += x; return r.item.p }
xs = [5, 2]
x = 10
a = Large(0, 0, 0, 0, 0, 0, 0, Ref(&xs[0]))
b = Large(0, 0, 0, 0, 0, 0, 0, Ref(&x))
print(*get(3, a), *get(4, b), xs, x)
""", "8 14 [8, 2] 14\n")

    def test_collection_resize_after_last_pointer_use(self):
        self.output(REF + """
Ref wrap(int *p) { return Ref(p) }
add(Ref r) { *r.p += 2 }
xs = [3, 4]
r = wrap(&xs[0])
add(r)
xs.append(5)
print(xs)
""", "[5, 4, 5]\n")

    def test_collection_resize_before_returned_pointer_use(self):
        source = REF + """
Ref wrap(int *p) { return Ref(p) }
Ref forward(Ref r) { return r }
xs = [3, 4]
r = forward(wrap(&xs[1]))
"""
        for change in ("xs.append(2)", "xs.clear()", "xs=[1]", "_=xs.pop()"):
            with self.subTest(change=change):
                self.reject(source + change + "\nprint(*r.p)", "borrowed element may have moved")

    def test_projected_specific_field_lifetime(self):
        self.output(PAIR + """
int *pick(Pair pair) { return pair.a }
xs = [1, 2]
ys = [3, 4]
p = pick(Pair(&xs[0], &ys[0]))
ys.append(7)
*p += 9
print(xs, ys)
""", "[10, 2] [3, 4, 7]\n")

    def test_projected_restrict_assignment(self):
        self.reject(UNIQUE + """
xs = [1, 2]
r = Unique(&xs[0], &xs[1])
r.left = &xs[-1]
""", "cannot prove fields")

    def test_projected_direct_and_shared_specializations(self):
        self.source(PAIR + """
left(Pair refs) { *refs.b += 1; return refs.a }
x = 1
y = 2
xs = [3, 4]
print(*left(Pair(&x, &y)))
print(*left(Pair(&xs[0], &y)))
print(*left(Pair(&x, &xs[1])))
print(*left(Pair(&xs[0], &xs[1])))
print(x, y, xs)
""")
        for flags in [(), ("--no-cache",)]:
            self.assertEqual(self.command("run", *flags).stdout, b"1\n3\n1\n3\n1 4 [3, 6]\n")
            query = "select key from instances where function='left'"
            rows = json.loads(self.command("query", "--format=json", *flags, query).stdout)
            self.assertEqual(len({row["key"] for row in rows}), 4)

    def test_nested_write_and_return_in_query_and_doc(self):
        self.source(NESTED + """
Ref relay(Nested n) { *n.spare.p = 3; return n.selected }
x = 1
y = 2
r = relay(Nested(Ref(&x), Ref(&y)))
print(*r.p)
""")
        query = "select signature from functions where name='relay'"
        rows = json.loads(self.command("query", "--format=json", query).stdout)
        self.command("doc")
        docs = "".join(p.read_text() for p in (self.work / "docs").glob("*.html"))
        for summary in (rows[0]["signature"], docs):
            self.assertIn("returns pointer into n.selected.p as .p", summary)
            self.assertIn("writes through n.spare.p", summary)

    def test_return_origin_change_invalidates_call_checks(self):
        source = PAIR + """
int *pick(Pair pair) { return pair.a }
use(restrict int *out, int *src) { *out = *src }
x = 1
y = 8
use(pick(Pair(&x, &y)), &y)
print(x)
"""
        self.output(source, "8\n")
        self.source(source.replace("pair.a", "pair.b"))
        for flags in ((), ("--no-cache",)):
            failed = self.command("check", *flags, status=1)
            self.assertIn(b"cannot prove", failed.stderr)
        self.output(source, "8\n")
