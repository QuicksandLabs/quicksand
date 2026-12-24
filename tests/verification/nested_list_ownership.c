#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/nested_list.c"

#ifndef NESTED_TAKE
#define NESTED_TAKE 0
#endif

extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char outer_storage[sizeof(Allocation) + 2 * sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char inner_storage[2][sizeof(Allocation) + 8];
static unsigned drops[2], outer_drops;
static bool fail_reserve;

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == E_MEMORY);
    return ERROR;
}

int reserve_unique_packed(State *s, PackedList *list, size_t extra, size_t width) {
    (void)s;
    assert(list->allocation == (Allocation *)(void *)outer_storage);
    assert(extra == 1 && width == sizeof(NestedCell) && list->length < 2);
    return fail_reserve ? ERROR : OK;
}

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    if (list.allocation == (Allocation *)(void *)outer_storage) {
        assert(!outer_drops);
        ++outer_drops;
        return;
    }
    unsigned id = list.allocation == (Allocation *)(void *)inner_storage[0] ? 0 : 1;
    assert(list.allocation == (Allocation *)(void *)inner_storage[id] && !drops[id]);
    ++drops[id];
}

int main(void) {
    PackedList outer = {.allocation = (Allocation *)(void *)outer_storage}, moved = {0};
    PackedList first = {.allocation = (Allocation *)(void *)inner_storage[0], .length = nondet_unsigned() % 3};
    PackedList second = {.allocation = (Allocation *)(void *)inner_storage[1], .length = nondet_unsigned() % 3};
    first.allocation->references = 41;
    second.allocation->references = 43;
    size_t first_length = first.length, second_length = second.length;
    assert(!rt_push_nested_list(NULL, &outer, &first));
    assert(!first.allocation && !first.length && outer.length == 1);
    assert(nested_cells(outer)[0].allocation == (Allocation *)(void *)inner_storage[0]);
    assert(nested_cells(outer)[0].length == first_length);
    fail_reserve = nondet_unsigned() % 2;
    int status = rt_push_nested_list(NULL, &outer, &second);
    if (fail_reserve) {
        assert(status == ERROR && outer.length == 1 && second.length == second_length);
        assert(second.allocation == (Allocation *)(void *)inner_storage[1]);
    } else {
        assert(status == OK && outer.length == 2 && !second.allocation && !second.length);
        assert(nested_cells(outer)[1].allocation == (Allocation *)(void *)inner_storage[1]);
        assert(nested_cells(outer)[1].length == second_length);
    }
    assert(!drops[0] && !drops[1] && !outer_drops);
    rt_move_nested_list(&moved, &outer);
    assert(!outer.allocation && !outer.length && moved.length == (fail_reserve ? 1 : 2));
    assert(nested_cells(moved)[0].allocation->references == 41);
    if (!fail_reserve) assert(nested_cells(moved)[1].allocation->references == 43);
    else release_unique_packed(second);
#if NESTED_TAKE
    size_t index = nondet_unsigned() % moved.length;
    NestedCell *cell = nested_cells(moved) + index;
    PackedList taken = {cell->allocation, cell->length};
    *cell = (NestedCell){0};
    assert(taken.allocation == (Allocation *)(void *)inner_storage[index]);
    assert(taken.length == (index ? second_length : first_length));
#endif
    rt_drop_nested_list(&moved);
#if NESTED_TAKE
    assert(!drops[index] && drops[1-index] == 1 && outer_drops == 1);
    release_unique_packed(taken);
    taken = (PackedList){0};
    assert(!taken.allocation && !taken.length);
#endif
    assert(!moved.allocation && !moved.length && drops[0] == 1 && drops[1] == 1 && outer_drops == 1);
    return 0;
}
