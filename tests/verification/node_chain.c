#include "node_chain.h"
#include <assert.h>
#include <stdint.h>

#ifndef NODE_REMOVE
#define NODE_REMOVE 0
#endif
_Static_assert(NODE_REMOVE >= 0 && NODE_REMOVE < 3, "fixture removal index");

typedef struct {
    uint64_t before;
    NodeBlock node;
    uint64_t after;
} Guarded;

int main(void) {
    Guarded slots[4] = {0};
    NodeBlock *head = NULL, *other = NULL;
    for (unsigned i = 0; i < 4; ++i) {
        slots[i].before = 123;
        slots[i].after = 456;
        node_chain_prepend(i < 3 ? &head : &other, &slots[i].node);
    }
    unsigned remove = NODE_REMOVE;
    node_chain_remove(&slots[remove].node);
    NodeBlock **link = &head;
    for (int i = 2; i >= 0; --i) {
        if ((unsigned)i == remove) continue;
        assert(*link == &slots[i].node);
        assert((*link)->previous == link);
        link = &(*link)->next;
    }
    assert(!*link);
    node_chain_prepend(&head, &slots[remove].node);
    assert(head == &slots[remove].node && head->previous == &head);
    node_chain_remove(head);
    for (int i = 2; i >= 0; --i) {
        if ((unsigned)i == remove) continue;
        assert(head == &slots[i].node && head->previous == &head);
        node_chain_remove(head);
    }
    assert(!head);
    assert(other == &slots[3].node && other->previous == &other && !other->next);
    node_chain_remove(other);
    assert(!other);
    for (unsigned i = 0; i < 4; ++i) {
        assert(slots[i].before == 123 && slots[i].after == 456);
    }
    return 0;
}
