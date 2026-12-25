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

/* Bounded handoff model for the compiler's proven, non-reentrant
 * pending interval. Either the alias dies, or the source dies and
 * the alias takes the same allocation. A failed interval leaves the
 * original owner for frame cleanup. Verify the production native
 * moves and destruction; this is not a proof of CFG dominance. */
int main(void) {
    Allocation a = {.references = 23};
    identity = &a;
    released = 0;
    PackedList homes[2] = {{&a, 3}, {0}}, result = {0};
    bool condition_failed = (nondet_unsigned() & 1) != 0;
    bool source_dies = (nondet_unsigned() & 1) != 0;
    bool branch_failed = (nondet_unsigned() & 1) != 0;
    bool returns = (nondet_unsigned() & 1) != 0;
    if (!condition_failed) {
        unsigned owner = 0;
        if (source_dies) {
            rt_move_unique_packed(&homes[1], &homes[0]);
            owner = 1;
        }
        assert(homes[owner].allocation == &a && homes[owner].length == 3);
        assert(!homes[1 - owner].allocation && !released);
        if (!branch_failed && returns) rt_move_unique_packed(&result, &homes[owner]);
    }
    rt_release_unique_packed_frame(homes, 2);
    if (result.allocation) {
        assert(result.allocation == &a && result.length == 3 && !released);
        rt_drop_unique_packed(&result);
    }
    assert(released == 1 && a.references == 23);
}
