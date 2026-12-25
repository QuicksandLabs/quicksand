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

/* Model a direct static-piece result crossing a callee and a relay.
 * Caller/relay may already own older arrays. A failed call or a null
 * result address must leave the caller's previous owner intact. */
static void static_piece_result_transfer(void) {
    Allocation previous = {.references = 7}, temporary = {.references = 19}, result = {.references = 42};
    objects[0] = &previous;
    objects[1] = &temporary;
    objects[2] = &result;
    for (unsigned j = 0; j < 3; ++j) reclaimed[j] = 0;
    PackedList homes[3] = {{&previous, 2}, {&temporary, 4}, {&result, 6}};
    bool success = (nondet_unsigned() & 1) != 0;
    bool wanted = (nondet_unsigned() & 1) != 0;
    if (success) rt_move_unique_packed(&homes[1], &homes[2]);
    rt_release_unique_packed_frame(&homes[2], 1);
    homes[2] = (PackedList){0}; // this callee frame has ceased to exist
    check_unique(homes);
    if (success && wanted) rt_move_unique_packed(&homes[0], &homes[1]);
    rt_release_unique_packed_frame(&homes[1], 1);
    homes[1] = (PackedList){0};
    if (success && wanted) {
        assert(homes[0].allocation == &result && homes[0].length == 6);
        assert(reclaimed[0] == 1 && reclaimed[1] == 1 && reclaimed[2] == 0);
    } else {
        assert(homes[0].allocation == &previous && homes[0].length == 2);
        assert(reclaimed[0] == 0 && reclaimed[1] == 1 && reclaimed[2] == 1);
    }
    check_unique(homes);
    rt_release_unique_packed_frame(&homes[0], 1);
    assert(reclaimed[0] == 1 && reclaimed[1] == 1 && reclaimed[2] == 1);
    assert(previous.references == 7 && temporary.references == 19 && result.references == 42);
}

/* Two owned packed fields use disjoint pointer/count pairs. A failed or
 * discarded product never publishes a field into the caller's frame. */
static void packed_product_result_transfer(void) {
    Allocation previous = {.references = 7}, left = {.references = 19}, right = {.references = 42};
    objects[0] = &previous;
    objects[1] = &left;
    objects[2] = &right;
    for (unsigned j = 0; j < 3; ++j) reclaimed[j] = 0;
    PackedList caller[3] = {{&previous,2},{0},{0}};
    PackedList callee[2] = {{&left,4},{&right,6}}, packet[2] = {{0}};
    bool success = (nondet_unsigned() & 1) != 0;
    bool wanted = (nondet_unsigned() & 1) != 0;
    if (success && wanted)
        for (unsigned j = 0; j < 2; ++j) {
            packet[j] = callee[j];
            callee[j] = (PackedList){0};
        }
    rt_release_unique_packed_frame(callee, 2);
    if (success && wanted)
        for (unsigned j = 0; j < 2; ++j)
            rt_move_unique_packed(&caller[j], &packet[j]);
    assert(!packet[0].allocation && !packet[0].length && !packet[1].allocation && !packet[1].length);
    if (success && wanted) {
        assert(caller[0].allocation == &left && caller[0].length == 4);
        assert(caller[1].allocation == &right && caller[1].length == 6);
        assert(reclaimed[0] == 1 && reclaimed[1] == 0 && reclaimed[2] == 0);
    } else {
        assert(caller[0].allocation == &previous && caller[0].length == 2 && !caller[1].allocation);
        assert(reclaimed[0] == 0 && reclaimed[1] == 1 && reclaimed[2] == 1);
    }
    check_unique(caller);
    rt_release_unique_packed_frame(caller, 3);
    for (unsigned j = 0; j < 3; ++j) assert(reclaimed[j] == 1);
    assert(previous.references == 7 && left.references == 19 && right.references == 42);
}

/* The actual thread callback moves exactly one native owner, or drops
 * it if adoption failed or no result was requested. Worker failure
 * leaves a zero-initialized result packet. Model the callback, not the
 * OS scheduler or allocator adoption itself. */
static void thread_list_result_transfer(void) {
    Allocation previous = {.references = 7}, local = {.references = 19}, result = {.references = 42};
    objects[0] = &previous;
    objects[1] = &local;
    objects[2] = &result;
    for (unsigned j = 0; j < 3; ++j) reclaimed[j] = 0;
    PackedList caller = {&previous, 2}, worker = {&result, 6}, temporary = {&local, 4};
    uint64_t packet[2] = {0};
    bool success = (nondet_unsigned() & 1) != 0;
    bool adopted = (nondet_unsigned() & 1) != 0;
    bool wanted = (nondet_unsigned() & 1) != 0;
    if (success) {
        packet[0] = (uintptr_t)worker.allocation;
        packet[1] = worker.length;
        worker = (PackedList){0};
    }
    rt_drop_unique_packed(&worker);
    rt_drop_unique_packed(&temporary);
    rt_thread_transfer_unique_list(success && adopted && wanted ? &caller : NULL, packet);
    assert(packet[0] == 0 && packet[1] == 0);
    if (success && adopted && wanted) {
        assert(caller.allocation == &result && caller.length == 6);
        assert(reclaimed[0] == 1 && reclaimed[2] == 0);
    } else {
        assert(caller.allocation == &previous && caller.length == 2);
        assert(reclaimed[0] == 0 && reclaimed[2] == 1);
    }
    assert(reclaimed[1] == 1);
    rt_drop_unique_packed(&caller);
    for (unsigned j = 0; j < 3; ++j) assert(reclaimed[j] == 1);
    assert(previous.references == 7 && local.references == 19 && result.references == 42);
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
    static_piece_result_transfer();
    packed_product_result_transfer();
    thread_list_result_transfer();
    return 0;
}
