from support import CompilerCase
from test_links import NODE


RING = NODE + """
struct Ring {
    pool(Node) nodes
    Node *? head
}
"""

PUSH = """
push(Ring *r, int v) {
    n = new(r->nodes) Node{v}
    h = r->head
    if h == none {
        n->next = n
        r->head = n
    } else {
        p = h->prev
        if p != none {
            p->next = n
            n->next = h
        }
    }
}
"""

REMOVE = """
remove(Ring *r, Node *n) {
    p = n->prev
    q = n->next
    if p != none && p != n { p->next = q }
    if r->head == n { r->head = q if q != n else none }
    free(n)
}
"""

PROGRAM = RING + PUSH + REMOVE + """
ring = Ring()
push(&ring, 10)
push(&ring, 20)
push(&ring, 30)
for i in 1..3 {
    n = ring.head
    if n != none {
        print(n->val)
        remove(&ring, n)
    }
}
print(ring.head == none)
"""

ONE = RING + """
r = Ring()
n = new(r.nodes) Node{2}
r.head = n
"""


class NodePools(CompilerCase):
    def test_ring_declared_in_spec(self):
        self.source(PROGRAM)
        self.command("check", "-Werror")
        output = b"10\n20\n30\ntrue\n"
        for flags in [(), (), ("--no-cache",)]:
            self.assertEqual(self.command("run", *flags).stdout, output)
        lowering = self.command("lower").stdout
        self.assertIn(b"allocate from a node pool", lowering)
        self.assertIn(b"update reciprocal links", lowering)

    def test_remove_head_middle_and_tail(self):
        self.output(RING + PUSH + REMOVE + """
r = Ring()
push(&r, 1)
push(&r, 2)
push(&r, 3)
h = r.head
if h != none {
    n = h->next
    if n != none { remove(&r, n) }
}
p = r.head
if p != none {
    q = p->next
    if q != none {
        print(p->val, q->val, q->prev == p, p->prev == q)
        remove(&r, q)
    }
}
first = r.head
if first != none {
    print(first->prev == first, first->next == first)
    remove(&r, first)
}
print(r.head == none)
""", "1 3 true true\ntrue true\ntrue\n")

    def test_pool_storage_is_stable_during_growth(self):
        self.output(RING + PUSH + """
r = Ring()
push(&r, 0)
first = r.head
for i in 1..4096 { push(&r, i) }
if first != none {
    print(first == r.head, first->val)
    last = first->prev
    if last != none { print(last->val, last->next == first) }
}
""", "true 0\n4096 true\n")

    def test_pool_slot_reuse_under_heap_limit(self):
        self.output(RING + PUSH + REMOVE + """
cycles(int count) heap(1KiB) {
    r = Ring()
    for i in 1..count {
        push(&r, i)
        h = r.head
        if h != none {
            assert h->val == i
            remove(&r, h)
        }
    }
    return r.head == none
}
print(cycles(20000))
""", "true\n")

    def test_unambiguous_owner_of_new_nodes(self):
        self.output(RING + """
r = Ring()
p = new(r.nodes) Node{2}
q = new(r.nodes) Node{3}
r.head = p
p->next = q
free(q)
print(r.head == p, p->next == none)
""", "true true\n")

    def test_fresh_empty_cursor_acquires_owner(self):
        self.output(ONE + """
Node *? cursor = none
cursor = r.head
if cursor != none { print(cursor->val) }
""", "2\n")

    def test_cursor_invalidation_tracks_adopted_owner(self):
        self.reject(ONE + """
Node *? cursor = none
cursor = r.head
r.head = none
free(n)
if cursor != none { print(cursor->val) }
""", "freed node")

    def test_cursor_cannot_switch_to_an_unrelated_pool(self):
        self.reject(ONE + """
s = Ring()
Node *? cursor = none
cursor = r.head
cursor = s.head
""", "cannot change allocation lifetimes")
        self.reject(ONE + """
Node *? cursor = none
for i in 1..3 { cursor = r.head }
""", "cannot change allocation lifetimes")

    def test_head_can_be_repaired_before_or_after_free(self):
        for steps in ["free(n)\nr.head = none", "r.head = none\nfree(n)"]:
            with self.subTest(steps=steps):
                self.output(ONE + steps + "\nprint(r.head == none)", "true\n")

    def test_owner_proof_through_a_forwarding_call(self):
        self.output(RING + PUSH + REMOVE + """
forward(Ring *r, Node *n) { remove(r, n) }
r = Ring()
push(&r, 1)
h = r.head
if h != none { forward(&r, h) }
print(r.head == none)
""", "true\n")

    def test_clear_before_freeing_loaded_node(self):
        self.output(RING + """
detach(Ring *r) {
    h = r->head
    if h != none {
        r->head = none
        free(h)
    }
}
r = Ring()
n = new(r.nodes) Node{1}
r.head = n
detach(&r)
print(r.head == none)
""", "true\n")

    def test_several_owner_fields(self):
        self.output(NODE + """
struct Ends {
    Node *? tail
    pool(Node) nodes
    Node *? head
}
r = Ends()
a = new(r.nodes) Node{1}
b = new(r.nodes) Node{2}
a->next = b
r.head = a
r.tail = b
r.tail = none
free(b)
print(r.head == a, a->next == none, r.tail == none)
""", "true true true\n")

    def test_typed_standalone_pool(self):
        for declaration in ["nodes = pool(Node)", "pool(Node) nodes = pool(Node)"]:
            with self.subTest(declaration=declaration):
                self.output(NODE + declaration + """
a = new(nodes) Node{1}
b = new(nodes) Node{2}
a->next = b
print(b->prev == a)
free(b)
print(a->next == none)
""", "true\ntrue\n")

    def test_separate_standalone_pools(self):
        self.output(NODE + """
s = pool(Node)
t = pool(Node)
a = new(s) Node{1}
b = new(t) Node{2}
free(a)
print(b->val)
free(b)
""", "2\n")

    def test_scope_drops_all_owners_and_unwinds_breaks(self):
        self.output(RING + PUSH + """
exercise() heap(256) {
    for i in 1..1024 {
        r = Ring()
        push(&r, i)
        if i == 1019 { break }
        if i % 2 == 0 { continue }
        assert r.head != none
    }
    if true {
        a = Ring()
        push(&a, 1)
        push(&a, 2)
        push(&a, 3)
    }
    b = Ring()
    push(&b, 2)
    push(&b, 3)
    push(&b, 4)
    return b.head != none
}
print(exercise())
""", "true\n")

    def test_nested_allocator_and_early_exit(self):
        self.output(RING + PUSH + """
read(int n) {
    apply (alloc = pool(1KiB)) {
        r = Ring()
        push(&r, n)
        h = r.head
        if h != none { return h->val }
        return 0
    }
}
print(read(4), read(5))
""", "4 5\n")

    def test_inline_pool_owner(self):
        self.output(RING + PUSH + """
inline run(int n) {
    r = Ring()
    push(&r, n)
    h = r.head
    return h->val if h != none else 0
}
print(run(9), run(10))
""", "9 10\n")

    def test_failure_rolls_back_new_storage(self):
        self.output(RING + PUSH + """
overflow() heap(256) {
    r = Ring()
    for i in 1..30 { push(&r, i) }
}
exercise() heap(512) {
    for i in 1..256 {
        match overflow() { err(OutOfMemory _) => {} }
    }
    r = Ring()
    push(&r, 7)
    h = r.head
    return h->val if h != none else 0
}
print(exercise())
""", "7\n")

    def test_cached_node_representation_changes(self):
        for source in [PROGRAM, PROGRAM.replace("int val", "int64 val"), PROGRAM]:
            self.source(source)
            self.command("build")
            image = (self.work / "main").read_bytes()
            self.command("build", "--no-cache", "-o", "fresh")
            self.assertEqual(image, (self.work / "fresh").read_bytes())
            self.assertEqual(self.command("run").stdout, b"10\n20\n30\ntrue\n")


class PoolFailures(CompilerCase):
    def test_plain_and_other_pool_nodes_cannot_be_stored(self):
        self.reject(ONE + "r.head = new Node{3}", "does not belong")
        self.reject(ONE + "s = Ring()\ns.head = n", "does not belong")

    def test_incompatible_pool_arguments(self):
        self.reject(RING + REMOVE + """
r = Ring()
s = Ring()
n = new(s.nodes) Node{1}
remove(&r, n)
""", "same pool")

    def test_incompatible_node_type(self):
        self.reject(NODE + """
struct Entry {
    Entry *? next
    Entry *? prev
    links next <-> prev
}
nodes = pool(Node)
n = new(nodes) Entry{}
""", "does not match")

    def test_plain_and_other_pool_nodes_cannot_be_linked(self):
        for source in ["new Node{1}", "new(s.nodes) Node{1}"]:
            with self.subTest(source=source):
                self.reject(ONE + f"s = Ring()\nn->next = {source}", "same pool")

    def test_head_must_be_repaired_on_all_paths(self):
        for rest in [
            "",
            "print(r.head == none)",
            "if i == 2 { r.head = none }",
            "r.head = new(r.nodes) Node{3}",
        ]:
            with self.subTest(rest=rest):
                self.reject(ONE + "i = n->val\nfree(n)\n" + rest, "owner field may refer")

    def test_self_reference_must_be_excluded(self):
        self.reject(RING + REMOVE.replace("q if q != n else none", "q") + """
r = Ring()
n = new(r.nodes) Node{1}
n->next = n
r.head = n
remove(&r, n)
""", "owner field may refer")

    def test_owner_must_be_repaired_before_failure_or_access(self):
        for code in ["return", "print(r->head == none)", "p = new(r->nodes) Node{1}; r->head = p", 'err("bad")']:
            with self.subTest(code=code):
                self.reject(RING + f"""
drop(Ring *r, Node *n) {{ free(n); {code} }}
r = Ring()
n = new(r.nodes) Node{{1}}
r.head = n
drop(&r, n)
""", "owner field may refer")

    def test_indirect_free_invalidates_the_callers_alias(self):
        self.reject(RING + """
detach(Ring *r) {
    h = r->head
    if h != none {
        r->head = none
        free(h)
    }
}
r = Ring()
n = new(r.nodes) Node{1}
r.head = n
detach(&r)
print(n->val)
""", "freed node")

    def test_pool_owner_cannot_be_copied_or_replaced(self):
        for tail in ["s = r", "s = copy(r)", "p = &r\ns = *p", "r = Ring()"]:
            with self.subTest(tail=tail):
                self.reject(ONE + tail, "pool")

    def test_pool_cannot_outlive_its_scope(self):
        self.reject(NODE + """
Node *? n = none
if true {
    nodes = pool(Node)
    n = new(nodes) Node{2}
}
""", "cannot outlive its pool")
        self.reject(RING + """
make() { r = Ring(); return &r }
p = make()
""", "cannot be returned")

    def test_pool_fields_cannot_be_borrowed_without_the_owner(self):
        for tail in ["p = &r.head", "p = &r.nodes", "p = &r\nq = &p->head", "s = r.nodes"]:
            with self.subTest(tail=tail):
                self.reject(ONE + tail, "pool field")

    def test_pure_may_not_mutate_through_owner(self):
        self.reject(RING + """
pure mutate(Ring *r) {
    p = r->head
    if p != none { p->val = 2 }
}
r = Ring()
mutate(&r)
""", "pure bound")

    def test_mutating_call_cannot_redirect_allocation(self):
        self.reject(RING + PUSH + """
r = Ring()
apply (alloc = pool(1KiB)) { push(&r, 1) }
""", "allocator that created it")

    def test_owner_cannot_be_passed_to_another_thread(self):
        self.reject(RING + """
worker(Ring *r) { return r->head == none }
r = Ring()
w = thread.start(worker, &r)
print(join(w))
""", "cannot escape to a worker")


class NodeArenas(CompilerCase):
    def test_reuse_under_heap_limit(self):
        self.output(NODE + """
check() heap(256) {
    a = arena()
    for i in 1..20000 {
        x = new(a) Node{i}
        y = new(a) Node{0}
        x->next = y
        assert y->prev == x && x->val == i
        a.reset()
    }
}
check()
print(1)
""", "1\n")

    def test_worker_can_create_a_local_arena(self):
        self.output(NODE + """
worker(int v) {
    scratch = arena()
    n = new(scratch) Node{v}
    return n->val
}
a = thread.start(worker, 3)
b = thread.start(worker, 4)
print(join(b), join(a))
""", "4 3\n")

    def test_reset_invalidates_all_pointers_into_the_group(self):
        for declaration in ["p = a", "p = copy(a)", "p = a->next"]:
            with self.subTest(declaration=declaration):
                self.reject(NODE + f"""
scratch = arena()
a = new(scratch) Node{{1}}
a->next = a
{declaration}
scratch.reset()
print(p == a)
""", "freed node")

    def test_an_arena_rejects_individual_frees(self):
        for site in ["free(n)", "release(n)"]:
            with self.subTest(site=site):
                self.reject(NODE + """
release(Node *p) { free(p) }
scratch = arena()
n = new(scratch) Node{1}
""" + site, "frees its nodes together")

    def test_independent_arenas_have_independent_lifetimes(self):
        self.output(NODE + """
scratch = arena()
persistent = arena()
a = new(scratch) Node{1}
b = new(persistent) Node{2}
scratch.reset()
print(b->val)
""", "2\n")
