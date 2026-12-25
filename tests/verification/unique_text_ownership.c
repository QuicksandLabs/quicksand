#include "../../runtime/pages.h"
#include <assert.h>
#include "text_header_transfer.h"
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

/* The flat result packet has static scalar/header words and separate
 * unique header words, selected at compile time. On success the callee
 * clears each owning source before its cleanup; the caller moves those
 * words into its existing homes. Failure and discard publish nothing. */
static void product_text_result_transfer(void) {
    _Alignas(Allocation) unsigned char storage[3][sizeof(Allocation) + 16] = {{0}};
    const unsigned refs[3] = {7,19,42};
    for (unsigned j = 0; j < 3; ++j) {
        objects[j] = (Allocation *)(void *)storage[j];
        objects[j]->references = refs[j];
        reclaimed[j] = 0;
    }
    unsigned char *caller[3] = {objects[0]->data, NULL, NULL};
    unsigned char *callee[2] = {objects[1]->data, objects[2]->data};
    unsigned char *packet[2] = {0};
    bool success = (nondet_unsigned() & 1) != 0;
    bool wanted = (nondet_unsigned() & 1) != 0;
    if (success && wanted)
        for (unsigned j = 0; j < 2; ++j) {
            packet[j] = callee[j];
            callee[j] = NULL;
        }
    rt_release_unique_whole_frame(callee, 2);
    if (success && wanted)
        for (unsigned j = 0; j < 2; ++j)
            rt_move_unique_whole_text(&caller[j], &packet[j]);
    assert(packet[0] == NULL && packet[1] == NULL);
    if (success && wanted) {
        assert(caller[0] == objects[1]->data && caller[1] == objects[2]->data);
        assert(reclaimed[0] == 1 && reclaimed[1] == 0 && reclaimed[2] == 0);
    } else {
        assert(caller[0] == objects[0]->data && caller[1] == NULL);
        assert(reclaimed[0] == 0 && reclaimed[1] == 1 && reclaimed[2] == 1);
    }
    check_unique(caller);
    rt_release_unique_whole_frame(caller, 3);
    for (unsigned j = 0; j < 3; ++j) {
        assert(reclaimed[j] == 1);
        assert(objects[j]->references == refs[j]);
    }
}

/* Bounded model of the emitted parameter-entry transfer (not a proof of
 * the x86 instruction encoding). The call packet holds an owner address,
 * so failed frame entry cannot consume the caller's independent value. */
static void argument_text_transfer(void) {
    _Alignas(Allocation) unsigned char storage[3][sizeof(Allocation) + 16] = {{0}};
    const unsigned refs[3] = {7,19,42};
    for (unsigned j = 0; j < 3; ++j) {
        objects[j] = (Allocation *)(void *)storage[j];
        objects[j]->references = refs[j];
        reclaimed[j] = 0;
    }
    unsigned char *caller[3] = {objects[0]->data, objects[1]->data, objects[2]->data};
    unsigned char *callee[2] = {0}, *outcome[2] = {0};
    unsigned char **packet[2] = {caller+1, caller+2};
    bool entered = (nondet_unsigned() & 1) != 0;
    bool failed = (nondet_unsigned() & 1) != 0;
    if (entered) {
        for (unsigned j = 0; j < 2; ++j) callee[j] = take_text_header(packet[j]);
        assert(!caller[1] && !caller[2]);
        if (failed)
            for (unsigned j = 0; j < 2; ++j) outcome[j] = take_text_header(callee+j);
        rt_release_unique_whole_frame(callee, 2);
    } else {
        assert(caller[1] == objects[1]->data && caller[2] == objects[2]->data);
        assert(!callee[0] && !callee[1]);
    }
    assert(caller[0] == objects[0]->data && reclaimed[0] == 0);
    rt_release_unique_whole_frame(caller, 3);
    if (entered && failed) {
        assert(outcome[0] == objects[1]->data && outcome[1] == objects[2]->data);
        assert(reclaimed[1] == 0 && reclaimed[2] == 0);
    }
    rt_release_unique_whole_frame(outcome, 2);
    for (unsigned j = 0; j < 3; ++j) {
        assert(reclaimed[j] == 1);
        assert(objects[j]->references == refs[j]);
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
    product_text_result_transfer();
    argument_text_transfer();
    return 0;
}
