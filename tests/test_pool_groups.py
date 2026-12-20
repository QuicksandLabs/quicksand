from support import CompilerCase
from test_cross_links import PAIR
from test_pools import RING


GROUP = PAIR + """
struct Lists {
    pool(Node) nodes
    pool(List) lists
}
"""

ANCHORED = PAIR + """
struct Lists {
    Node *? current
    pool(List) lists
    pool(Node) nodes
    List *? selected
}
"""

EXAMPLE = """
store = Lists()
n = new(store.nodes) Node{3}
l = new(store.lists) List{}
l->tail = n
"""

MUTATE = RING + """
change(Ring *r) {
    p = r->head
    if p != none { p->val = 2 }
    panic("stopped")
}
forward(Ring *r) { change(r) }
r = Ring()
a = new(r.nodes) Node{1}
r.head = a
alias = a
"""


class SharedPoolOwner(CompilerCase):
    def test_two_slots_with_cross_type_reciprocals(self):
        self.output(GROUP + EXAMPLE + """
print(n->tail_of == l, l->tail == n)
free(n)
print(l->tail == none)
free(l)
""", "true true\ntrue\n")

    def test_allocation_across_call_chain(self):
        self.output(GROUP + """
assign(Lists *storage, List *l, int v) {
    n = new(storage->nodes) Node{v}
    l->head = n
}
forward(Lists *storage, List *l, int v) { assign(storage, l, v) }
storage = Lists()
l = new(storage.lists) List{}
forward(&storage, l, 13)
n = l->head
if n != none { print(n->val, n->head_of == l) }
""", "13 true\n")

    def test_head_proofs_are_per_node_type(self):
        self.output(ANCHORED + EXAMPLE + """
store.current = n
store.selected = l
store.current = none
free(n)
print(store.selected == l, l->tail == none)
store.selected = none
free(l)
""", "true true\n")

    def test_unrepaired_root_still_requires_proof(self):
        self.reject(ANCHORED + EXAMPLE + """
store.current = n
store.selected = l
store.selected = none
free(n)
print(store.current == none)
""", "owner field")

    def test_owners_cannot_cross(self):
        self.reject(GROUP + EXAMPLE + """
other = Lists()
p = new(other.nodes) Node{4}
l->head = p
""", "same pool")
        self.reject(GROUP + """
connect(Lists *s, List *l) { l->head = new(s->nodes) Node{4} }
""" + EXAMPLE + """
other = Lists()
connect(&other, l)
""", "same pool")

    def test_allocation_requires_correct_member(self):
        self.reject(GROUP + "s = Lists()\nn = new(s.lists) Node{1}", "does not match")
        self.reject(ANCHORED + "s = Lists()\nn = new(s.selected) List{}", "expected a pool field")

    def test_pool_cleanup_under_budget(self):
        self.output(GROUP + """
exercise() heap(2KiB) {
    for i in 1..3000 {
        s = Lists()
        p = new(s.nodes) Node{i}
        l = new(s.lists) List{p, p}
        assert p->head_of == l
    }
}
exercise()
print("done")
""", "done\n")

    def test_panicking_pool_mutation_invalidates_aliases(self):
        for access in ("a->val", "alias->val", "r.head == none"):
            with self.subTest(access=access):
                self.reject(MUTATE + f"match forward(&r) {{ panic(_) => print({access}) }}", "moved value")

    def test_error_release_retains_valid_aliases(self):
        self.output(MUTATE.replace("panic(", "err(") + """
match forward(&r) { err(_) => print(alias->val, r.head == a) }
""", "2 true\n")

    def test_independent_owner_survives_failure(self):
        self.output(MUTATE + """
s = Ring()
b = new(s.nodes) Node{3}
s.head = b
match forward(&r) { panic(_) => print(b->val, s.head == b) }
""", "3 true\n")

    def test_parallel_inference_and_pool_rechecks_agree(self):
        def kernels(start):
            return "".join(f"int kernel{i}(int x) {{ return x ^ {i} }}\n" for i in range(start, start + 48))

        for value in (2, 4, 2):
            self.source(GROUP + kernels(0) + """
measure(int x) {
    s = Lists()
    n = new(s.nodes) Node{x}
    l = new(s.lists) List{n, n}
    free(l)
    assert n->head_of == none
    return n->val
}
""" + kernels(48) + f"print(measure(kernel95({value})))")
            self.command("build", "-j4")
            parallel = (self.work / "main").read_bytes()
            self.command("build", "-j1", "--no-cache", "-o", "serial")
            self.assertEqual(parallel, (self.work / "serial").read_bytes())
            self.assertEqual(self.command("run", "-j4").stdout, f"{value ^ 95}\n".encode())
