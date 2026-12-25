#include "../../runtime/pages.h"
#include "../../runtime/unique_packed.c"
#include "../../runtime/packed_list.c"
#include <assert.h>

extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 8];
static Allocation previous;
static unsigned reclaimed[2], attempts;
static bool fail_copy;

void reclaim_local(Allocation *owner) {
    assert(owner == (Allocation *)(void *)storage || owner == &previous);
    unsigned id = owner == &previous;
    assert(!reclaimed[id]);
    ++reclaimed[id];
}

Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    assert(bytes == 8);
    ++attempts;
    return fail_copy ? NULL : (Allocation *)(void *)storage;
}

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == E_MEMORY);
    return ERROR;
}

int main(void) {
    uint32_t input[2] = {nondet_unsigned(), nondet_unsigned()};
    uint32_t first = input[0], second = input[1];
    Allocation *copy = (Allocation *)(void *)storage;
    copy->references = 41;
    previous.references = 17;
    PackedList caller = {0}, callee = {0}, relay = {0}, result = {&previous, 7};
    fail_copy = nondet_unsigned() % 2;
    bool entered = nondet_unsigned() % 2, success = nondet_unsigned() % 2, wanted = nondet_unsigned() % 2;
    bool relayed = nondet_unsigned() % 2;
    int status = rt_clone_unique_span(NULL, &caller, (unsigned char *)input, 2, LIST | U32);
    assert(attempts == 1);
    if (fail_copy) {
        assert(status == ERROR && !caller.allocation);
        assert(result.allocation == &previous && result.length == 7);
        rt_drop_unique_packed(&result);
        assert(reclaimed[0] == 0 && reclaimed[1] == 1);
        assert(input[0] == first && input[1] == second);
        return 0;
    }
    assert(status == OK && caller.allocation == copy && caller.length == 2);
    assert(scalar_cell_bits(copy->data, U32) == input[0]);
    assert(scalar_cell_bits(copy->data + 4, U32) == input[1]);
    // Model the emitted entry stores: the frame guard precedes this move.
    if (entered) {
        callee.allocation = caller.allocation;
        callee.length = caller.length;
        caller.allocation = NULL;
        caller.length = 0;
    }
    assert((caller.allocation != NULL) != (callee.allocation != NULL));
    // A borrowed-argument relay owns only the explicit clone. A
    // successful taking callee returns that owner, and the relay either
    // moves it to the outer result or discharges it on a later failure
    // or discard. The original input never enters an owning cell.
    if (entered && success) rt_move_unique_packed(&relay, &callee);
    if (entered && success && relayed && wanted) rt_move_unique_packed(&result, &relay);
    rt_drop_unique_packed(&relay);
    rt_release_unique_packed_frame(&callee, 1);
    callee = (PackedList){0};
    rt_drop_unique_packed(&caller);
    if (entered && success && relayed && wanted) {
        assert(result.allocation == copy && result.length == 2);
        assert(reclaimed[0] == 0 && reclaimed[1] == 1);
    } else {
        assert(result.allocation == &previous && result.length == 7);
        assert(reclaimed[0] == 1 && reclaimed[1] == 0);
    }
    rt_drop_unique_packed(&result);
    assert(reclaimed[0] == 1 && reclaimed[1] == 1);
    assert(copy->references == 41 && previous.references == 17);
    assert(input[0] == first && input[1] == second);
    return 0;
}
