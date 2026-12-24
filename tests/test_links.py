import random

from support import CompilerCase, ROOT


NODE = """
struct Node {
    int val
    Node *? next
    Node *? prev
    links next <-> prev
}
"""

CHAIN = NODE + """
a = new Node{1}
b = new Node{2}
c = new Node{3}
a->next = b
b->next = c
"""

REMOVE = """
remove(Node *n) {
    p = n->prev
    q = n->next
    if p != none && p != n { p->next = q }
    free(n)
}
"""


class LinkedNodes(CompilerCase):
    def test_linked_list_example_builds_cleanly(self):
        self.source((ROOT / "tests/examples/linked_list.q").read_bytes())
        self.command("check", "-Werror")
        for flags in [(), (), ("--no-cache",)]:
            self.assertEqual(self.command("run", *flags).stdout, b"10\n20\n30\n30\n10\n")

    def test_managed_node_cleanup_selected_for_each_anchor(self):
        self.output("""
struct TextNode {
    str label
    TextNode *? next
    TextNode *? prev
    links next <-> prev
}
struct NumberNode {
    int value
    NumberNode *? next
    NumberNode *? prev
    links next <-> prev
}
struct Owner {
    pool(NumberNode) numbers
    pool(TextNode) texts
    TextNode *? head
}
noinline push(Owner *owner, int n) {
    owner->head = new(owner->texts) TextNode{str(n)}
}
noinline visit(int n) {
    owner = Owner()
    push(&owner, n)
    p = owner.head
    if p != none { print(p->label) }
    a = new(owner.numbers) NumberNode{17}
    print(a->value)
}
visit(42)
a = new NumberNode{13}
b = new TextNode{"name"}
b->label = "changed"
print(a->value,b->label)
free(b)
apply (alloc = pool(4KiB)) {
    c = new TextNode{"scoped"}
    print(c->label)
}
""", "42\n17\n13 changed\nscoped\n")

    def test_cached_anchor_cleanup_tracks_changed_field_layout(self):
        source = NODE + """
noinline visit() {
    p = new Node{PAYLOAD}
    print(p->val)
}
visit()
"""
        for value, expected, managed in [("1", b"1\n", False),
                                          ('"abc"', b"abc\n", True),
                                          ("2", b"2\n", False)]:
            program = source.replace("PAYLOAD", value)
            if managed:
                program = program.replace("int val", "str val")
            self.source(program)
            listing = self.command("build", "--asm").stdout
            self.assertEqual(b"<rt_nodes_open_owned>" in listing, managed)
            self.command("build", "--no-cache", "-o", "fresh")
            self.assertEqual((self.work / "main").read_bytes(), (self.work / "fresh").read_bytes())
            self.assertEqual(self.command("run").stdout, expected)

    def test_managed_arena_reset_and_failure_cleanup(self):
        self.output("""
struct TextNode {
    str label
    TextNode *? next
    TextNode *? prev
    links next <-> prev
}
noinline fail(int n) heap(4KiB) {
    nodes = arena()
    for i in 0..n {
        p = new(nodes) TextNode{str(i)}
        assert p->label.len() > 0
        nodes.reset()
    }
    p = new(nodes) TextNode{"ending"}
    print(p->label)
    print(p->label[n])
}
for i in 0..8 {
    match fail(10) { panic(OutOfBounds _) => {} }
}
print("done")
""", "ending\n" * 9 + "done\n")

    def test_self_ring_insertion_and_automatic_cut(self):
        self.output(NODE + """
a = new Node{1}
a->next = a
assert a->prev == a
b = new Node{2}
b->next = a->next
a->next = b
assert a->prev == b && a->next == b
assert b->prev == a && b->next == a
free(b)
print(a->next == none, a->prev == none)
free(a)
""", "true true\n")

    def test_free_does_not_splice(self):
        self.output(CHAIN + """
free(b)
print(a->next == none, c->prev == none)
""", "true true\n")

    def test_splice_in_both_directions(self):
        self.output(REMOVE + CHAIN + """
remove(b)
print(a->next == c, c->prev == a)
remove(a)
print(c->prev == none)
remove(c)
""", "true true\ntrue\n")

    def test_splice_singleton_and_two_node_rings(self):
        self.output(NODE + REMOVE + """
a = new Node{1}
b = new Node{2}
a->next = b
b->next = a
remove(b)
print(a->next == a, a->prev == a)
remove(a)
""", "true true\n")

    def test_replace_both_endpoints(self):
        self.output(CHAIN + """
a->next = c
print(a->next == c, c->prev == a, b->next == none, b->prev == none)
b->prev = a
print(a->next == b, b->prev == a, c->prev == none)
b->prev = none
print(a->next == none, none == b->prev)
""", "true true true true\ntrue true true\ntrue true\n")

    def test_idempotent_updates_and_aliasing(self):
        self.output(CHAIN + """
p = b
p->prev = a
p->next = c
p->next = p->next
print(a->next == p, c->prev == p)
p->next = p
print(a->next == none, c->prev == none, b->next == b, b->prev == b)
""", "true true\ntrue true true true\n")

    def test_multiple_reciprocal_pairs_are_independent(self):
        self.output("""
struct Cell {
    Cell *? east
    Cell *? west
    Cell *? north
    Cell *? south
    links east <-> west
    links north <-> south
}
a = new Cell{}
b = new Cell{}
c = new Cell{}
a->east = b
a->north = c
b->north = c
c->east = a
print(a->north == none, b->west == a, c->south == b)
free(b)
print(a->east == none, c->south == none, c->east == a, a->west == c)
""", "true true true\ntrue true true true\n")

    def test_initializer_and_nullable_fields(self):
        self.output(CHAIN + """
d = new Node{4, next = a, prev = c}
e = new Node{5, none, none}
print(d->next == a, d->prev == c, a->prev == d, c->next == d)
print(e->next == none, e->prev == none)
""", "true true true true\ntrue true\n")

    def test_payload_accesses_use_field_width(self):
        self.output("""
struct Sample {
    int8 level
    bool ready
    Sample *? previous
    uint16 count
    Sample *? next
    float value
    int64 offset
    links previous <-> next
}
a = new Sample{-7, true, none, 65535, none, 2.25, -123456789123}
b = new Sample{5, false, a, 0, none, -0.5, 3}
a->level += b->level
a->value += b->value
b->offset = a->offset
print(a->level, a->ready, a->count, a->next == b, a->value, b->offset)
free(b)
print(a->next == none, a->count)
""", "-2 true 65535 true 1.75 -123456789123\ntrue 65535\n")

    def test_assignment_through_alias_observed_by_caller(self):
        self.output("""
change(Node *p, int delta) { p->val += delta }
read(const Node *p) { return p->val }
""" + CHAIN + """
p = a->next
if p != none { change(p, 40) }
print(read(b))
""", "42\n")

    def test_nullable_guard_short_circuit(self):
        self.output(CHAIN + """
p = a->next
q = a->prev
if p != none && p->val == 2 { print(p->val) }
if q == none || q->val > 0 { print(1) }
print(p != none && p->val == 2, q != none && q->val == 2)
print(p->val if p != none else -1)
print(-1 if q == none else q->val)
""", "2\n1\ntrue false\n2\n-1\n")

    def test_nullable_cursors_can_be_rebound_and_rechecked(self):
        self.output(CHAIN + """
Node *? cursor = none
cursor = a
while cursor != none && cursor->val < 3 {
    print(cursor->val)
    cursor = cursor->next
}
if cursor == none { print(-1) } else { print(cursor->val) }
cursor = none
print(cursor == none)
""", "1\n2\n3\ntrue\n")

    def test_proven_distinct_local_after_free(self):
        self.output(CHAIN + """
m = a->next
if m != none && m != a {
    free(a)
    print(m->val, m->prev == none)
}
""", "2 true\n")

    def test_free_summary_through_helper(self):
        self.output("""
dispose(Node *n) { free(n) }
release(Node *n) { dispose(n) }
""" + CHAIN + """
release(b)
print(a->next == none, c->prev == none)
""", "true true\n")

    def test_cut_all_pairings_against_reference(self):
        random_values = random.Random(2548)
        count = 11
        for direction in ["next", "prev"]:
            adjacent = [[None, None] for _ in range(count)]
            live = set(range(count))
            program = [NODE] + [f"p{j} = new Node{{{j}}}" for j in range(count)]
            expected = []

            def cut(index, axis):
                linked = adjacent[index][axis]
                if linked is not None:
                    adjacent[linked][1 - axis] = None
                    adjacent[index][axis] = None

            for step in range(90):
                source = random_values.choice(sorted(live))
                if step in (29, 47, 67, 88):
                    program.append(f"free(p{source})")
                    live.remove(source)
                    cut(source, 0)
                    cut(source, 1)
                else:
                    target = random_values.choice([None] + sorted(live))
                    target_name = "none" if target is None else f"p{target}"
                    axis = int(direction == "prev") ^ (step % 3 == 0)
                    field = ["next", "prev"][axis]
                    program.append(f"p{source}->{field} = {target_name}")
                    cut(source, axis)
                    if target is not None:
                        cut(target, 1 - axis)
                        adjacent[source][axis] = target
                        adjacent[target][1 - axis] = source
                if step % 9 == 8:
                    for index in sorted(live):
                        for axis, field in enumerate(("next", "prev")):
                            value = adjacent[index][axis]
                            target = "none" if value is None else f"p{value}"
                            program.append(f"print(p{index}->{field} == {target})")
                            expected.append("true\n")
            self.output("\n".join(program), "".join(expected))


class LinkSafety(CompilerCase):
    def test_link_declaration_requires_two_distinct_optional_fields(self):
        examples = [
            ("Bad *? a; Bad *? b; links a <-> a", "two distinct fields"),
            ("Bad *a; Bad *? b; links a <-> b", "requires a Bad *? field"),
            ("Bad *? a; int b; links a <-> b", "requires a Bad *? field"),
            ("Bad *? a; Bad *? b; links a <-> nope", "unknown link field"),
            ("Bad *? a; Bad *? b; links a <-> b; links b <-> a", "already has"),
            ("Bad *? a; Bad *? b; Bad *? rogue; links a <-> b", "part of a reciprocal link"),
        ]
        for fields, message in examples:
            with self.subTest(fields=fields):
                self.reject(f"struct Bad {{ {fields} }}\nprint(1)", message)

    def test_plain_stored_alias_is_rejected(self):
        for symbol in ("*", "*?"):
            with self.subTest(symbol=symbol):
                self.reject(NODE + f"struct Cursor {{ Node {symbol} at }}", "requires a reciprocal link field")
        self.reject(CHAIN + "pair = (a, 1)", "requires a reciprocal link field")
        self.reject(CHAIN + "xs = [a, b]", "storing a borrowed pointer in a list")

    def test_construction_checks_required_and_duplicate_fields(self):
        for term, diagnostic in [
            ("Node(1, none, none)", "initialized with new"),
            ("new Node{next = none}", "missing initializer"),
            ("new Node{1, val = 2}", "duplicate node initializer"),
            ("new Node{1, b = 2}", "unknown node field"),
            ("new Node{1, none, none, 4}", "too many node initializers"),
        ]:
            with self.subTest(term=term):
                self.reject(NODE + "n = " + term, diagnostic)

    def test_cannot_take_an_untracked_address(self):
        self.reject(CHAIN + "p = &a->val", "borrowing a linked node field")
        self.reject(CHAIN + "p = *a", "cannot be copied or moved by value")
        self.reject("x = 2\nfree(&x)", "allocated node")

    def test_null_requires_proof_before_dereference_or_free(self):
        for term in ["print(a->next->val)", "free(a->next)", "q = a->next\nq->prev = a"]:
            with self.subTest(term=term):
                self.reject(CHAIN + term, "checked against none")
        self.reject(CHAIN + "Node *p = none", "nullable node pointer")
        self.reject(CHAIN + "Node *p = a->next", "cannot convert Node *? to Node *")
        self.reject(CHAIN + "q = a->next\nif q != none { q = none; print(q->val) }", "checked against none")

    def test_rejects_mutation_through_transitive_const(self):
        for term in ["p->val = 0", "free(p)", "p->next = c", "q = p->next\nif q != none { free(q) }"]:
            with self.subTest(term=term):
                self.reject(CHAIN + "const Node *p = a\n" + term, "through a const pointer")

    def test_free_invalidates_a_copied_local(self):
        for use in ["q = a", "q = copy(a)", "Node *q = a", "q = a if a->val > 0 else b"]:
            with self.subTest(alias=use):
                self.reject(CHAIN + use + "\nfree(a)\nprint(q->val)", "freed node")

    def test_free_invalidates_possible_loaded_alias(self):
        self.reject(CHAIN + "m = a->next\nfree(a)\nif m != none { print(m->val) }", "freed node")
        self.reject(CHAIN + "m = b->next\nif m != none { free(m); print(c->val) }", "freed node")
        self.reject(CHAIN + "m = b->next\nif m != none { free(c); print(m->val) }", "freed node")

    def test_free_is_affine_on_all_paths(self):
        for program in [
            "free(a)\nfree(a)",
            "if a->val > 0 { free(a) }\nprint(a->next == none)",
            "for i in 1..2 { print(a->val); free(a) }",
            "a->next = a\nm = a->next\nfree(a)\nprint(m == none)",
        ]:
            with self.subTest(program=program):
                self.reject(CHAIN + program, "freed node")

    def test_reassignment_invalidates_prior_guard_across_backedges(self):
        self.reject(CHAIN + """
p = a->next
if p != none {
    for i in 1..3 {
        print(p->val)
        p = none
    }
}
""", "cursor may have changed")
        self.reject(CHAIN + """
Node *? p = none
for i in 1..2 {
    if p != none { free(b); print(p->val) }
    p = a->next
}
""", "freed node")

    def test_callee_free_summary_reaches_earlier_aliases(self):
        for body in ["free(p)", "if p->val > 0 { free(p) }", "q = p\nfree(q)"]:
            with self.subTest(body=body):
                self.reject(f"discard(Node *p) {{ {body} }}\n" + CHAIN + """
d = b
discard(b)
print(d->val)
""", "freed node")

    def test_unknown_which_argument_was_freed(self):
        self.reject("""
remove_next(Node *p) {
    q = p->next
    if q != none { free(q) }
}
""" + CHAIN + "remove_next(a)\nprint(b->val)", "freed node")

    def test_free_is_rechecked_after_rhs_and_arguments(self):
        discard = "destroy(Node *p) { free(p); return 1 }\n"
        self.reject(discard + CHAIN + "a->val = destroy(a)", "freed node")
        self.reject(discard + "put(Node *p, int v) { p->val = v }\n" + CHAIN +
                    "put(a, destroy(a))", "freed node")

    def test_free_in_helper_is_observed_on_error_edges(self):
        self.reject("""
fail(Node *p) { free(p); err("failed") }
""" + CHAIN + """
match fail(a) {
    err(_) => print(a->val)
}
""", "freed node")

    def test_change_is_not_pure(self):
        for change in ["free(p)", "p->next = none", "p->val = 2"]:
            with self.subTest(change=change):
                self.reject(f"pure bad(Node *p) {{ {change} }}\n" + CHAIN + "bad(a)", "pure bound")

    def test_callee_panic_invalidates_affected_graph(self):
        for access in ["a->val", "alias->val", "b->prev == none"]:
            with self.subTest(access=access):
                self.reject("""
change(Node *p) { p->next = none; panic("changed") }
forward(Node *p) { change(p) }
""" + CHAIN + f"""
alias = a
match forward(a) {{ panic(_) => print({access}) }}
""", "moved value")

    def test_read_only_panic_and_handled_error_allow_subsequent_access(self):
        self.output("""
read(const Node *p) { panic("reading") }
change(Node *p) { p->val = 4; err("changed") }
""" + CHAIN + """
match read(a) { panic(_) => print(a->val) }
match change(a) { err(_) => print(a->val) }
""", "1\n4\n")

    def test_lifetime_must_cover_both_directions(self):
        self.reject(NODE + "make(int v) { return new Node{v} }\nprint(make(2)->val)", "cannot escape")
        self.reject(NODE + """
attach(Node *n) {
    child = new Node{2}
    n->next = child
}
a = new Node{1}
attach(a)
""", "cannot outlive")
        for allocator in ["pool(512)", "arena"]:
            with self.subTest(allocator=allocator):
                self.reject(NODE + f"""
Node *? p = none
apply (alloc = {allocator}) {{ p = new Node{{1}} }}
""", "cannot escape its allocator")
                self.reject(NODE + f"""
n = new Node{{1}}
apply (alloc = {allocator}) {{ n->next = new Node{{2}} }}
""", "cannot outlive")

    def test_no_implicit_sharing_with_worker(self):
        self.reject(NODE + """
worker(Node *n) { return n->val }
n = new Node{2}
w = thread.start(worker, n)
print(join(w))
""", "cannot escape to a worker")


class NodeLifetime(CompilerCase):
    def test_node_reuse_under_tight_heap_limit(self):
        self.output(NODE + """
reuse() heap(256) {
    for i in 1..20000 {
        n = new Node{i}
        assert n->next == none && n->prev == none
        assert n->val == i
        n->next = n
        free(n)
    }
}
reuse()
print("ok")
""", "ok\n")

    def test_node_allocation_reports_memory_failure(self):
        self.output(NODE + """
deny() heap(0) { p = new Node{1}; return p->val }
match deny() { err(OutOfMemory e) => print(e) }
""", "OutOfMemory\n")

    def test_region_release_at_each_exit(self):
        self.output(NODE + """
exercise() heap(2KiB) {
    for i in 1..1024 {
        apply (alloc = pool(512)) {
            n = new Node{i}
            n->next = n
            if i % 3 == 0 { continue }
            assert n->val == i
        }
    }
}
exercise()
print(1)
""", "1\n")

    def test_failure_cleaned_before_another_call(self):
        self.output(NODE + """
fail() {
    a = new Node{1}
    b = new Node{2}
    a->next = b
    b->next = a
    panic("failed")
}
test_failure() heap(512) {
    for i in 1..1024 {
        match fail() { panic(_) => {} }
    }
}
test_failure()
print("reclaimed")
""", "reclaimed\n")

    def test_inline_failure_and_success(self):
        self.output(NODE + """
inline read(int n) {
    a = new Node{n}
    if n < 0 { panic("negative") }
    return a->val
}
verify() heap(512) {
    for i in 1..1024 {
        match read(-i) { panic(_) => {} }
        assert read(i) == i
    }
}
verify()
print("ok")
""", "ok\n")

    def test_worker_owns_its_own_nodes(self):
        self.output(NODE + """
worker(int value) {
    a = new Node{value}
    b = new Node{value + 1}
    a->next = b
    return a->val + b->val
}
a = thread.start(worker, 20)
b = thread.start(worker, 30)
print(join(b), join(a))
""", "61 41\n")
