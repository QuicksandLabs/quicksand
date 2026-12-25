#include "../../runtime/pages.h"
#include <assert.h>
#include "../../runtime/unique_packed.c"

extern unsigned nondet_unsigned(void);

static Allocation *objects[3];
static unsigned reclaimed[3];

void reclaim_local(Allocation *owner) {
    unsigned id = 0;
    while (id < 3 && objects[id] != owner) ++id;
    assert(id < 3);
    assert(reclaimed[id] == 0);
    ++reclaimed[id];
}

/* The compiler's closed print interval has no owner mutation or
 * jump into the interval. Earlier output can fail before the list is
 * observed; the staged alias is absent in both cases. Check the actual
 * native move and destruction protocol, not the CFG recognizer. */
static void direct_print_observation(void) {
    Allocation previous = {.references = 7}, source = {.references = 19}, discarded = {.references = 42};
    objects[0] = &previous;
    objects[1] = &source;
    objects[2] = &discarded;
    for (unsigned j = 0; j < 3; ++j) reclaimed[j] = 0;
    PackedList caller = {&previous, 1}, homes[3] = {{&source, 2}, {0}, {&discarded, 3}};
    bool earlier_failed = (nondet_unsigned() & 1) != 0;
    bool print_failed = (nondet_unsigned() & 1) != 0;
    bool returns = (nondet_unsigned() & 1) != 0;
    if (!earlier_failed) {
        const PackedList *observation = &homes[0];
        assert(observation->allocation == &source && observation->length == 2);
        assert(!reclaimed[1] && !homes[1].allocation);
    }
    if (!earlier_failed && !print_failed && returns) {
        rt_move_unique_packed(&caller, &homes[0]);
        assert(caller.allocation == &source && caller.length == 2 && !reclaimed[1]);
    }
    rt_release_unique_packed_frame(homes, 3);
    assert(reclaimed[2] == 1 && !homes[1].allocation);
    rt_drop_unique_packed(&caller);
    for (unsigned j = 0; j < 3; ++j) assert(reclaimed[j] == 1);
    assert(previous.references == 7 && source.references == 19 && discarded.references == 42);
}

/* An explicit clone observes the original owner directly, and either
 * produces an independent fresh allocation or fails before publishing
 * one. Use the actual native move and destructor for the result cells. */
static void direct_clone_observation(void) {
    Allocation source = {.references = 7}, fresh = {.references = 19}, previous = {.references = 42};
    objects[0] = &source;
    objects[1] = &fresh;
    objects[2] = &previous;
    for (unsigned j = 0; j < 3; ++j) reclaimed[j] = 0;
    PackedList owner = {&source, 2}, result = {&previous, 1}, staged = {0};
    bool allocated = (nondet_unsigned() & 1) != 0;
    bool wanted = (nondet_unsigned() & 1) != 0;
    if (allocated) {
        // Allocation/copy is separately exercised by the C runtime and
        // scalar snapshot proofs; this models the resulting owner.
        staged = (PackedList){&fresh, owner.length};
        if (wanted) rt_move_unique_packed(&result, &staged);
        rt_drop_unique_packed(&staged);
    } else reclaimed[1] = 1; /* no allocation to reclaim */
    assert(owner.allocation == &source && owner.length == 2 && !reclaimed[0]);
    assert(!staged.allocation);
    if (allocated && wanted) assert(result.allocation == &fresh && result.length == 2);
    else assert(result.allocation == &previous && result.length == 1);
    rt_drop_unique_packed(&result);
    rt_drop_unique_packed(&owner);
    for (unsigned j = 0; j < 3; ++j) assert(reclaimed[j] == 1);
    assert(source.references == 7 && fresh.references == 19 && previous.references == 42);
}

int main(void) { direct_print_observation(); direct_clone_observation(); return 0; }
