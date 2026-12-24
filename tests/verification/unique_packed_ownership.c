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

static void check_unique(const PackedList *slots) {
    for (unsigned id = 0; id < 3; ++id) {
        unsigned live = 0;
        for (unsigned j = 0; j < 3; ++j)
            if (slots[j].allocation == objects[id]) ++live;
        assert(live + reclaimed[id] == 1);
    }
}

int main(void) {
    Allocation a = {.references = 7}, b = {.references = 19}, c = {.references = 42};
    objects[0] = &a;
    objects[1] = &b;
    objects[2] = &c;
    PackedList slots[3] = {0};
    for (unsigned j = 0; j < 3; ++j) {
        unsigned id = nondet_unsigned() % 4;
        if (id < 3) slots[j] = (PackedList){objects[id], id + 1};
        for (unsigned k = 0; k < j; ++k)
            __ESBMC_assume(!slots[j].allocation || slots[j].allocation != slots[k].allocation);
    }
    for (unsigned id = 0; id < 3; ++id) {
        bool live = false;
        for (unsigned j = 0; j < 3; ++j)
            live |= slots[j].allocation == objects[id];
        reclaimed[id] = !live;
    }
    check_unique(slots);
    unsigned source = nondet_unsigned() % 3, destination = nondet_unsigned() % 3;
    if (nondet_unsigned() % 2) {
        PackedList old = slots[source];
        rt_move_unique_packed(&slots[destination], &slots[source]);
        assert(slots[destination].allocation == old.allocation && slots[destination].length == old.length);
        if (source != destination) assert(!slots[source].allocation && !slots[source].length);
    } else {
        rt_drop_unique_packed(&slots[source]);
        assert(!slots[source].allocation && !slots[source].length);
    }
    check_unique(slots);
    assert(a.references == 7 && b.references == 19 && c.references == 42);
    rt_release_unique_packed_frame(slots, 3);
    for (unsigned j = 0; j < 3; ++j) assert(reclaimed[j] == 1);
    return 0;
}
