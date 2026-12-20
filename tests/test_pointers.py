import json

from support import CompilerCase


PAIR = """
struct Pair { int x; int y }
"""

SWAP = """
swap(restrict int *a, int *b) {
    tmp = *a
    *a = *b
    *b = tmp
}
"""


class SafePointers(CompilerCase):
    def test_aliasing_writes(self):
        self.output("""
x = 7
int *p = &x
q = &x
*q += 5
*p--
x += 3
print(*p, *q, x, p == q, p != &x, *(&*p))
""", "14 14 14 true false 14\n")

    def test_word_layout(self):
        self.output(PAIR + """
x = 7
p = &x
print(sizeof(p), alignof(int *), sizeof(&x), sizeof(Pair *))
""", "8 8 8 8\n")

    def test_scalar_types(self):
        self.output("""
int8 small = -3
uint64 large = 18446744073709551615
float ratio = 1.25
double value = 3.5
flag = true
*&small *= 2
*&large -= 10
*&ratio += 0.5
*&value *= 2
*&flag = !flag
print(small, large, ratio, value, flag)
""", "-6 18446744073709551605 1.75 7.0 false\n")

    def test_overlapping_parameters(self):
        self.output(PAIR + """
adjust(Pair *whole, int *part) {
    before = whole->x
    *part += 10
    whole->y = whole->x - before
    return *whole
}
a = Pair(2, 4)
print(adjust(&a, &a.x), a)
""", "Pair(x=12, y=10) Pair(x=12, y=10)\n")

    def test_snapshot_order(self):
        self.output("""
inc(int *p) { *p += 1; return *p }
x = 0
print(x, inc(&x), x)
print(x + inc(&x))
print([x, inc(&x), x])
print((x, inc(&x), x))
print(x == inc(&x))
x += inc(&x)
print(x)
""", "0 1 1\n3\n[2, 3, 3]\n(3, 4, 4)\nfalse\n11\n")

    def test_recursion_and_inline_calls(self):
        self.output("""
inline increase(int *p) { *p += 1 }
int panic descend(int *p, int n) {
    if n == 0 { return *p }
    increase(p)
    return descend(p, n - 1)
}
x = 1
print(descend(&x, 8), x)
""", "9 9\n")

    def test_inferred_type_and_return(self):
        self.output("""
write(p, n) { *p = n; return p }
x = 3
double y = 4.5
print(*write(&x, 6), *write(&y, 0.5), x, y)
""", "6 0.5 6 0.5\n")

    def test_transitive_field_projection(self):
        self.output(PAIR + """
struct Group { int first; Pair second; int third }
Pair *nested(Group *g) { return &g->second }
int *last(Pair *pair) { return &pair->y }
int *forward(Group *g) { return last(nested(g)) }
g = Group(5, Pair(7, 11), 13)
*forward(&g) += 1
print(g, forward(&g) == &g.second.y)
""", "Group(first=5, second=Pair(x=7, y=12), third=13) true\n")

    def test_conditional_return_and_none(self):
        self.output("""
int *? find(bool ok, int *p) {
    if ok { return p }
    return none
}
int *choose(bool flag, int *x, int *y) { return x if flag else y }
x = 2
y = 7
a = find(false, &x) ?? &y
*a += 3
*choose(false, &x, &y) += 1
match find(true, &x) {
    ok(p) => *p += 5
    none => print(0)
}
print(x, y)
""", "7 11\n")

    def test_return_summary_with_separate_exits(self):
        self.output("""
int *choose(bool flag, int *x, int *y) {
    if flag { return x }
    return y
}
x = 2
y = 7
*choose(true, &x, &y)++
*choose(false, &x, &y)--
print(x, y)
""", "3 6\n")

    def test_receiver_alias(self):
        self.output("""
struct Box {
    int x
    update() {
        p = &this.x
        q = &x
        *p += 3
        *q *= 2
    }
}
a = Box(1)
a.update()
print(a)
""", "Box(x=8)\n")

    def test_by_value_isolation(self):
        self.output(PAIR + """
mutate(Pair a) {
    p = &a.y
    *p = 10
    return a
}
original = Pair(1, 2)
print(mutate(original), original)
""", "Pair(x=1, y=10) Pair(x=1, y=2)\n")

    def test_const_aliases_and_live_local_const(self):
        self.output("""
read(const int *a, const int *b) { return *a + *b }
const int *relay(const int *p) { return p }
x = 7
const int *p = &x
q = relay(p)
x = 13
print(read(p, q), *q)
""", "26 13\n")

    def test_restrict_propagation(self):
        self.output(PAIR + SWAP + """
int *last(Pair *pair) { return &pair->y }
rotate(restrict int *x, int *y) { swap(x, y) }
p = Pair(3, 5)
rotate(&p.x, last(&p))
print(p)
""", "Pair(x=5, y=3)\n")

    def test_restrict_overlap_is_rejected(self):
        for source in [
            "x=1\np=&x\nswap(p,&x)",
            "int *identity(int *p) { return p }\nx=1\nswap(&x, identity(&x))",
            "relay(int *a,int *b) { swap(a,b) }\nx=1\ny=2\nrelay(&x,&y)",
            "x=1\ny=2\np=&y if true else &x\nswap(p,&x)",
        ]:
            with self.subTest(source=source):
                self.reject(SWAP + source, "cannot prove 'a' and 'b' disjoint")

    def test_const_guarantees(self):
        cases = (
            ("write(const int *p) { *p = 0 }", "cannot write through a const pointer"),
            ("x=1\nconst int *p=&x\nint *q=p", "cannot convert const int * to int *"),
            ("let x=1\nlet int *p=&x", "cannot convert const int * to int *"),
            ("read(const int *a,int *b){ *b=0; return *a }\nx=1\nprint(read(&x,&x))", "disjoint"),
        )
        for source, error in cases:
            with self.subTest(source=source):
                self.reject(source, error)

    def test_large_arguments_need_explicit_copy(self):
        head = """
struct Large { int a; int b; int c; int d; int e }
change(Large item, int *p) { *p = 9; return item.a }
item = Large(1, 2, 3, 4, 5)
"""
        self.reject(head + "print(change(item,&item.a))", "use copy")
        self.output(head + "print(change(copy(item),&item.a), item.a)", "1 9\n")

    def test_local_addresses_cannot_escape(self):
        for source in [
            "bad() { x=1; return &x }",
            "bad(int x) { return &x }",
            PAIR + "bad(Pair x) { return &x.y }",
            "bad(int *p) { y=2; return &y if true else p }",
            "int *relay(int *p){return p}\nbad(){x=0;return relay(&x)}",
            "bad(){ x=1; p=&x; return copy(p) }",
        ]:
            with self.subTest(source=source):
                self.reject(source, "cannot return a pointer into local value")

    def test_arm_local_cannot_escape(self):
        self.reject("""
int? find(bool ok, int x) { if ok { return x }; return none }
x = 7
p = match find(true, x) { ok(n) => &n none => &x }
print(*p)
""", "pointer outlives borrowed value")

    def test_panic_invalidates_all_aliases(self):
        head = """
bad(int *p) { *p=9; panic("failed") }
forward(int *p) { bad(p) }
x = 2
p = &x
q = &x
"""
        for tail in [
            "match bad(p) { panic(_) => print(x) }",
            "match forward(p) { panic(_) => print(*p) }",
            "match bad(p) { panic(_) => print(*q) }",
            "match forward(&x) { panic(_) => {} }\nprint(x)",
        ]:
            with self.subTest(tail=tail):
                self.reject(head + tail, "use of moved value")
        self.output(head + "match forward(&x) { panic(_) => x=7 }\nprint(*q)", "7\n")

    def test_error_path_and_read_only_panic(self):
        self.output("""
bad(int *p) { *p=9; err("failed") }
read(const int *p) { panic("failed") }
x = 2
match bad(&x) { err(_) => print(x) }
match read(&x) { panic(_) => print(x) }
""", "9\n9\n")

    def test_unsafe_operations_are_rejected(self):
        cases = (
            ("p+1", "operator '+'"),
            ("p<&x", "only equality"),
            ("(uint64)p", "pointer casts"),
            ("(int *)1", "pointer casts"),
            ("p[0]", "indexing requires"),
            ("str(p)", "cannot format"),
            ('f"ptr {p}"', "cannot interpolate"),
            ("p", "cannot print"),
            ("*x", "expected a safe pointer"),
            ("*&(x+1)", "stable variable"),
        )
        for term, error in cases:
            with self.subTest(term=term):
                self.reject("x=1\np=&x\nprint(" + term + ")", error)

    def test_invariants_and_scalar_owners(self):
        self.reject("""
struct Packet { int x; invariant x >= 0 }
a = Packet(1)
p = &a.x
*p = -1
""", "constrained")
        self.reject(PAIR + "scalar a=Pair(1,2)\np=&a.x", "scalar local")

    def test_write_is_not_pure(self):
        self.reject("pure change(int *p) { *p=1 }", "pure bound")

    def test_no_pointer_escape_to_workers_or_tail_calls(self):
        cases = (
            "#from <sched> import Scheduler\nread(const int *p){return *p}\nx=1\n"
            "apply(sched=Scheduler()){h=spawn read(&x);print(await h)}",
            "#import <thread>\nread(int *p){return *p}\nx=1\nh=thread.start(read,&x)\nprint(join(h))",
            "read(int *p){return *p}\nrelay(int n){become read(&n)}\nprint(relay(2))",
        )
        for source in cases:
            with self.subTest(source=source):
                self.reject(source, "a borrowed pointer cannot escape")

    def test_worker_local_borrows(self):
        self.output("""
#import <thread>
run(n) { p=&n; *p+=2; return n }
handle = thread.start(run, 7)
print(join(handle))
""", "9\n")

    def test_bounds_and_overflow_are_not_elided(self):
        self.fails("x=0\np=&x\n*p=1\nxs=[9]\nprint(xs[x])", "OutOfBounds")
        self.fails("high(int *p){*p=2147483647}\nx=1\nhigh(&x)\nprint(x+1)", "IntegerOverflow")

    def test_loop_motion_sees_mutation(self):
        self.reject("""
x = 1
p = &x
for i in 0..3 { print(hoist(x+1)); *p += 1 }
""", "hoist input")

    def test_cache_preserves_return_origin(self):
        source = PAIR + SWAP + """
int *part(Pair *p) { return &p->y }
v = Pair(1, 2)
swap(&v.x, part(&v))
print(v)
"""
        self.output(source, "Pair(x=2, y=1)\n")
        self.source(source.replace("p->y", "p->x"))
        for args in [(), ("--no-cache",)]:
            result = self.command("check", *args, status=1)
            self.assertIn(b"disjoint", result.stderr)
        self.output(source, "Pair(x=2, y=1)\n")

    def test_pointer_summaries(self):
        self.source(PAIR + """
int *part(Pair *p) { p->x = 0; return &p->y }
v = Pair(1, 2)
print(*part(&v))
""")
        query = "select signature from functions where name='part'"
        rows = json.loads(self.command("query", "--format=json", query).stdout)
        self.assertEqual(len(rows), 1)
        self.assertIn("returns pointer into p", rows[0]["signature"])
        self.assertIn("writes through p", rows[0]["signature"])
        self.command("doc")
        text = "".join(page.read_text() for page in (self.work / "docs").glob("*.html"))
        self.assertIn("returns pointer into p", text)
        self.assertIn("writes through p", text)
