#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/nested_list_update.c"

#ifndef NESTED_UPDATE_MODE
#define NESTED_UPDATE_MODE 0
#endif

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 3 * sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char cell0[sizeof(Allocation)+8], cell1[sizeof(Allocation)+8];
static _Alignas(uintptr_t) unsigned char incoming[sizeof(Allocation)+8];
static unsigned dropped[3];
static Reason failed;

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == P_INDEX || reason == E_MEMORY);
    failed = reason;
    return reason == P_INDEX ? PANIC : ERROR;
}

int reserve_unique_packed(State *s, PackedList *list, size_t extra, size_t width) {
    assert(list->allocation == (Allocation *)(void *)storage && list->length <= 2);
    assert(extra == 1 && width == sizeof(NestedCell));
    return NESTED_UPDATE_MODE == 2 ? failure(s, E_MEMORY) : OK;
}

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    unsigned id = list.allocation == (Allocation *)(void *)cell0 ? 0 :
                  list.allocation == (Allocation *)(void *)cell1 ? 1 : 2;
    assert(id != 2 || list.allocation == (Allocation *)(void *)incoming);
    assert(!dropped[id]);
    ++dropped[id];
}

int main(void) {
    size_t length = nondet_unsigned() % 3;
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = length};
    NestedCell before[] = {{(Allocation *)(void *)cell0, nondet_unsigned() % 4},
                          {(Allocation *)(void *)cell1, nondet_unsigned() % 4}};
    nested_cells(list)[0] = before[0];
    nested_cells(list)[1] = before[1];
    PackedList item = {(Allocation *)(void *)incoming, nondet_unsigned() % 4};
    size_t item_length = item.length;
    uint64_t index = nondet_uint64_t();
    bool relative = nondet_unsigned() % 2;
    int64_t offset = signed_bits(index);
    bool inserting = NESTED_UPDATE_MODE == 1 || NESTED_UPDATE_MODE == 2;
    bool pop = NESTED_UPDATE_MODE == 4, reverse = NESTED_UPDATE_MODE == 5;
    bool valid = reverse || (pop ? length != 0 : relative ?
        offset >= -(int64_t)length && (inserting ? offset <= 0 : offset < 0) :
        offset >= 0 && (inserting ? (uint64_t)offset <= length : (uint64_t)offset < length));
    unsigned flags = relative ? RELATIVE : 0;
    int result;
#if NESTED_UPDATE_MODE == 0
    result = rt_set_nested_list(NULL, &list, &item, index, flags);
#elif NESTED_UPDATE_MODE == 1 || NESTED_UPDATE_MODE == 2
    result = rt_insert_nested_list(NULL, &list, &item, index, flags);
#elif NESTED_UPDATE_MODE == 3
    result = rt_remove_nested_list(NULL, &list, &item, index, flags);
#elif NESTED_UPDATE_MODE == 4
    result = rt_pop_nested_list(NULL, &list, &item);
#else
    result = rt_reverse_nested_list(NULL, &list);
#endif
    assert(list.allocation == (Allocation *)(void *)storage);
    if (!valid || NESTED_UPDATE_MODE == 2) {
        assert(result == (valid ? ERROR : PANIC) && failed == (valid ? E_MEMORY : P_INDEX));
        assert(item.allocation == (Allocation *)(void *)incoming && item.length == item_length);
        assert(list.length == length && !dropped[0] && !dropped[1] && !dropped[2]);
        for (size_t j = 0; j < length; ++j) {
            assert(nested_cells(list)[j].allocation == before[j].allocation);
            assert(nested_cells(list)[j].length == before[j].length);
        }
        return 0;
    }
    assert(result == OK && !failed);
    if (reverse) {
        assert(list.length == length && !dropped[0] && !dropped[1] && !dropped[2]);
        assert(item.allocation == (Allocation *)(void *)incoming && item.length == item_length);
        for (size_t j = 0; j < length; ++j) {
            assert(nested_cells(list)[j].allocation == before[length-1-j].allocation);
            assert(nested_cells(list)[j].length == before[length-1-j].length);
        }
        return 0;
    }
    size_t position = pop ? length-1 : (size_t)(relative ? offset + (int64_t)length : offset);
    if (NESTED_UPDATE_MODE == 0 || inserting) {
        assert(!item.allocation && !item.length);
        assert(list.length == length + (unsigned)inserting);
        assert(nested_cells(list)[position].allocation == (Allocation *)(void *)incoming);
        assert(nested_cells(list)[position].length == item_length);
        assert(!dropped[2]);
        for (size_t j = 0; j < length; ++j) {
            assert(dropped[j] == (unsigned)(!inserting && j == position));
            if (!inserting && j == position) continue;
            size_t after = j + (unsigned)(inserting && j >= position);
            assert(nested_cells(list)[after].allocation == before[j].allocation);
            assert(nested_cells(list)[after].length == before[j].length);
        }
    } else {
        assert(list.length == length - 1 && dropped[2] == 1 && !dropped[0] && !dropped[1]);
        assert(item.allocation == before[position].allocation && item.length == before[position].length);
        for (size_t j = 0; j < list.length; ++j) {
            assert(nested_cells(list)[j].allocation == before[j + (j >= position)].allocation);
            assert(nested_cells(list)[j].length == before[j + (j >= position)].length);
        }
    }
    return 0;
}
