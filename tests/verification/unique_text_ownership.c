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
    assert(!reclaimed[id]);
    ++reclaimed[id];
}

static void check_unique(unsigned char *const *slots) {
    for (unsigned id = 0; id < 3; ++id) {
        unsigned live = 0;
        for (unsigned j = 0; j < 3; ++j)
            if (slots[j] == objects[id]->data) ++live;
        assert(live + reclaimed[id] == 1);
    }
}

int main(void) {
    _Alignas(Allocation) unsigned char storage[3][sizeof(Allocation) + 16] = {{0}};
    unsigned char *slots[3] = {0};
    const unsigned refs[3] = {7,19,42};
    for (unsigned j = 0; j < 3; ++j) {
        objects[j] = (Allocation *)(void *)storage[j];
        objects[j]->references = refs[j];
    }
    for (unsigned j = 0; j < 3; ++j) {
        unsigned id = nondet_unsigned() % 4;
        if (id < 3) slots[j] = objects[id]->data;
        for (unsigned k = 0; k < j; ++k)
            __ESBMC_assume(!slots[j] || slots[j] != slots[k]);
    }
    for (unsigned id = 0; id < 3; ++id) {
        bool live = false;
        for (unsigned j = 0; j < 3; ++j) live |= slots[j] == objects[id]->data;
        reclaimed[id] = !live;
    }
    check_unique(slots);
    unsigned source = nondet_unsigned() % 3, destination = nondet_unsigned() % 3;
    if (nondet_unsigned() % 2) {
        unsigned char *old = slots[source], *prior_destination = slots[destination];
        bool validated = nondet_unsigned() % 2 != 0;
        if (validated) {
            rt_move_unique_whole_text(&slots[destination], &slots[source]);
            assert(slots[destination] == old);
            if (source != destination) assert(!slots[source]);
        } else {
            // A validation failure branches before the ownership move.
            assert(slots[source] == old && slots[destination] == prior_destination);
        }
    } else {
        rt_drop_unique_whole_text(&slots[source]);
        assert(!slots[source]);
    }
    check_unique(slots);
    for (unsigned j = 0; j < 3; ++j) assert(objects[j]->references == refs[j]);
    rt_release_unique_whole_frame(slots, 3);
    for (unsigned j = 0; j < 3; ++j) assert(reclaimed[j] == 1);
    return 0;
}
