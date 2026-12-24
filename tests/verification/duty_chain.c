#include "duty_layout.h"
#include <assert.h>

#ifndef DUTY_REMOVE
#define DUTY_REMOVE 0
#endif
_Static_assert(DUTY_REMOVE >= 0 && DUTY_REMOVE < 4, "fixture removal index");

typedef struct {
    uint64_t before;
    Duty node;
    uint64_t after;
} Guarded;

static int finish(struct State *state, void *out, void *payload) {
    (void)state;
    (void)out;
    (void)payload;
    return 0;
}

int main(void) {
    Guarded slots[4] = {0};
    unsigned payloads[4] = {0, 1, 2, 3};
    Duty *head = NULL;
    for (unsigned i = 0; i < 4; ++i) {
        slots[i].before = 123;
        slots[i].after = 456;
        if (i < 3) duty_track(&head, &slots[i].node, &payloads[i], finish);
    }
    unsigned remove = DUTY_REMOVE;
    duty_consume(&head, &slots[remove].node);
    assert(!slots[remove].node.next && !slots[remove].node.payload && !slots[remove].node.cleanup);
    Duty *next = head;
    for (int i = 2; i >= 0; --i) {
        if ((unsigned)i == remove) continue;
        assert(next == &slots[i].node);
        assert(next->payload == &payloads[i] && next->cleanup == finish);
        next = next->next;
    }
    assert(!next);
    if (remove < 3) {
        Duty *prior = head;
        duty_track(&head, &slots[remove].node, &payloads[remove], finish);
        assert(head == &slots[remove].node && head->next == prior);
        Duty popped = duty_pop(&head);
        assert(popped.payload == &payloads[remove] && popped.cleanup == finish && popped.next == prior);
        assert(head == prior);
    }
    for (int i = 2; i >= 0; --i) {
        if ((unsigned)i == remove) continue;
        assert(head == &slots[i].node);
        Duty item = duty_pop(&head);
        assert(item.payload == &payloads[i] && item.cleanup == finish);
    }
    assert(!head);
    for (unsigned i = 0; i < 4; ++i) {
        assert(slots[i].before == 123 && slots[i].after == 456);
    }
    return 0;
}
