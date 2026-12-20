from support import CompilerCase


PAIR = """
struct Node {
    int val
    Node *? next
    Node *? prev
    List *? head_of
    List *? tail_of
    links next <-> prev
}

struct List {
    Node *? head
    Node *? tail
    links head <-> Node.head_of
    links tail <-> Node.tail_of
}
"""

READY = PAIR + """
first = new Node{1}
last = new Node{2}
items = new List{}
items->head = first
items->tail = last
first->next = last
"""

ENTRY = """
struct Entry {
    str name
    int id
    Entry *? next
    Entry *? prev
    list(int) samples
    links next <-> prev
}
"""


class CrossRecordLinks(CompilerCase):
    def test_head_tail_clear_on_free(self):
        self.output(READY + """
print(first->head_of == items, last->tail_of == items)
free(first)
print(items->head == none, items->tail == last, last->prev == none)
free(last)
print(items->head == none, items->tail == none)
free(items)
""", "true true\ntrue true true\ntrue true\n")

    def test_reverse_links_clear_on_free(self):
        self.output(READY + """
free(items)
print(first->head_of == none, last->tail_of == none, first->next == last)
""", "true true true\n")

    def test_replace_either_end(self):
        self.output(READY + """
other = new List{}
other->tail = first
last->tail_of = other
print(other->tail == last, items->tail == none, first->tail_of == none)
items->head = last
print(last->head_of == items, first->head_of == none)
""", "true true true\ntrue true\n")

    def test_bidirectional_initialization_in_either_declaration_order(self):
        nodes, lists = PAIR.strip().split("\n\n")
        for pair in (nodes + "\n" + lists, lists + "\n" + nodes):
            with self.subTest(pair=pair):
                self.output(pair + """
n = new Node{7}
items = new List{n, n}
print(n->head_of == items, n->tail_of == items)
free(n)
print(items->head == none, items->tail == none)
""", "true true\ntrue true\n")

    def test_cross_type_group_lifetime(self):
        self.output(PAIR + """
scratch = arena()
n = new(scratch) Node{7}
items = new(scratch) List{n, n}
print(n->head_of == items, items->tail == n)
scratch.reset()
""", "true true\n")
        self.reject(PAIR + """
a = arena()
b = arena()
n = new(a) Node{1}
items = new(b) List{}
items->head = n
""", "same pool")

    def test_free_summary_follows_cross_type_links(self):
        self.reject("""
remove_first(List *items) {
    p = items->head
    if p != none { free(p) }
}
""" + READY + "remove_first(items)\nprint(first->val)", "freed node")

    def test_types_must_point_back_to_each_other(self):
        self.reject(PAIR.replace("List *? head_of", "Node *? head_of"), "requires a List *? field")
        self.reject(PAIR.replace("Node.head_of", "Node.missing"), "unknown link field")
        self.reject(PAIR.replace("Node.head_of", "Missing.head_of"), "same module")
        self.reject(PAIR.replace("Node.tail_of", "Node.head_of"), "already has a reciprocal link")


class NodeContents(CompilerCase):
    def test_owned_field_overwrite_and_release(self):
        self.output(ENTRY + """
a = new Entry{"alpha", 1, none, none, [2, 3]}
b = new Entry{"beta", 2, none, a, [4]}
saved = a->name
copy_of_samples = a->samples
a->name = b->name
a->samples = b->samples
print(saved, copy_of_samples)
print(a->name, a->samples, b->prev == a)
free(b)
print(a->name, a->samples, a->next == none)
free(a)
print(saved, copy_of_samples)
""", "alpha [2, 3]\nbeta [4] true\nbeta [4] true\nalpha [2, 3]\n")

    def test_dynamic_text_survives_creator_frame_and_free(self):
        self.output(ENTRY + """
set_name(Entry *p, int id) { p->name = f"item {id}" }
e = new Entry{"", 7, none, none, [1]}
set_name(e, 17)
previous = e->name
set_name(e, 23)
current = e->name
free(e)
print(previous, current)
""", "item 17 item 23\n")

    def test_array_storage_must_not_escape_stack(self):
        self.output(ENTRY + """
fill(Entry *e, int v) {
    int a[3] = [v, v, v]
    e->samples = a
}
e = new Entry{"x", 3, none, none, [1]}
fill(e, 5)
xs = e->samples
free(e)
print(xs)
""", "[5, 5, 5]\n")

    def test_typed_pool_with_managed_payload(self):
        self.output(ENTRY + """
nodes = pool(Entry)
for i in 1..512 {
    e = new(nodes) Entry{str(i), i, none, none, [i]}
    assert e->name == str(i) && e->samples[0] == i
    free(e)
}
print("complete")
""", "complete\n")

    def test_reclaim_managed_payload_on_failure(self):
        self.output(ENTRY + """
create(int n) {
    e = new Entry{str(n), n, none, none, [n]}
    e->next = e
    panic("stopped")
}
exercise() heap(2KiB) {
    for i in 1..1024 {
        match create(i) { panic(_) => {} }
    }
}
exercise()
print("reclaimed")
""", "reclaimed\n")

    def test_reject_outer_storage_write(self):
        self.reject(ENTRY + """
e = new Entry{"x", 3, none, none, [1]}
apply (alloc = pool(1KiB)) { e->name = str(e->id) }
""", "scoped storage")
        self.reject(ENTRY + """
store(Entry *p, int i) { p->name = str(i) }
e = new Entry{"x", 3, none, none, [1]}
apply (alloc = pool(1KiB)) { store(e, 8) }
""", "scoped storage")

    def test_owned_payload_cannot_escape_scoped_allocator(self):
        self.reject(ENTRY + """
name = ""
apply (alloc = pool(1KiB)) {
    n = new Entry{str(123), 1, none, none, [1]}
    name = n->name
}
print(name)
""", "scoped allocator storage")
        self.reject(ENTRY + """
make() {
    apply (alloc = pool(1KiB)) {
        n = new Entry{str(123), 1, none, none, [1]}
        return n->samples
    }
}
print(make())
""", "cannot outlive its scoped allocator")
