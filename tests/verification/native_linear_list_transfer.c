#include "../../runtime/pages.h"
#include <assert.h>
#include "../../runtime/unique_packed.c"

extern unsigned nondet_unsigned(void);
static Allocation *identity;
static unsigned released;

void reclaim_local(Allocation *owner) {
    assert(owner == identity && !released);
    ++released;
}

/* Scope: actual native owner moves/destruction through a bounded
 * transfer chain and read-only call, with arbitrary propagated failure
 * before the alias receives the owner. The compiler separately proves
 * the non-reentrant interval and call's read-only def-use graph. */
int main(void) {
    Allocation allocation = {.references = 31};
    identity = &allocation;
    released = 0;
    PackedList homes[4] = {{&allocation, 3}, {0}, {0}, {0}};
    PackedList alias = {0};
    unsigned steps = 1 + nondet_unsigned() % 3, owner = 0;
    bool failed = false;
    for (unsigned j = 0; j < steps; ++j) {
        if (nondet_unsigned() & 1) {
            failed = true;
            break;
        }
        assert(homes[owner].allocation == &allocation && !released);
        rt_move_unique_packed(&homes[j+1], &homes[owner]);
        owner = j+1;
        // A scalar call observes the native list and does not take it.
        const PackedList *borrowed = &homes[owner];
        assert(borrowed->allocation == &allocation && borrowed->length == 3);
        assert(!released && !alias.allocation);
    }
    if (!failed && !(nondet_unsigned() & 1)) {
        rt_move_unique_packed(&alias, &homes[owner]);
        assert(alias.allocation == &allocation && alias.length == 3 && !released);
    }
    rt_release_unique_packed_frame(homes, 4);
    if (alias.allocation) {
        assert(!released);
        rt_drop_unique_packed(&alias);
    }
    assert(released == 1 && allocation.references == 31);
}
