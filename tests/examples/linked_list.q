// TARGETS: x86-64
// EXPECT: remove: no alloc, no bounds check
// EXPECT: main: alloc
struct Node {
    int val
    Node *? next
    Node *? prev
    links next <-> prev
}

remove(Node *node) {
    before = node->prev
    after = node->next
    if before != none {
        before->next = after
    }
    free(node)
}

forward(const Node *head) {
    const Node *? cursor = head
    while cursor != none {
        print(cursor->val)
        cursor = cursor->next
    }
}

backward(const Node *tail) {
    const Node *? cursor = tail
    while cursor != none {
        print(cursor->val)
        cursor = cursor->prev
    }
}

first = new Node{10}
middle = new Node{20}
last = new Node{30}
first->next = middle
middle->next = last
forward(first)

remove(middle)
assert first->next == last
assert last->prev == first
backward(last)

free(first)
assert last->prev == none
free(last)
