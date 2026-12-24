#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list_insert.c"

#ifndef HEADER_INSERT_MODE
#define HEADER_INSERT_MODE 0
#endif

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 3 * sizeof(uintptr_t)];
static _Alignas(uintptr_t) unsigned char relocated[sizeof(Allocation) + 3 * sizeof(uintptr_t)];
static unsigned char first[16], second[16], inserted[16];
static bool fails, moves;
static Reason failed;

int rt_fail_code(State *s, Reason problem) {
    (void)s;
    assert(problem == P_INDEX || problem == E_MEMORY);
    failed = problem;
    return problem == P_INDEX ? PANIC : ERROR;
}

int reserve_unique_packed(State *s, PackedList *list, size_t extra, size_t width) {
    assert(extra == 1 && width == sizeof(uintptr_t) && list->length <= 2);
    if (fails) return failure(s, E_MEMORY);
    if (moves) {
        Allocation *fresh = (Allocation *)(void *)relocated;
        if (list->length) ((HeaderCell *)(void *)fresh->data)[0] = header_cell(*list, 0);
        if (list->length == 2) ((HeaderCell *)(void *)fresh->data)[1] = header_cell(*list, 1);
        list->allocation = fresh;
    }
    return OK;
}

int main(void) {
    size_t length = nondet_unsigned() % 3;
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = length};
    header_cells(list)[0] = first;
    header_cells(list)[1] = second;
    unsigned char *source = nondet_unsigned() % 2 ? inserted : NULL;
    unsigned char *original = source;
    bool unique = HEADER_INSERT_MODE >= 3, relative = nondet_unsigned() % 2;
    fails = HEADER_INSERT_MODE % 3 == 2;
    moves = HEADER_INSERT_MODE % 3 == 1;
    uint64_t index = nondet_uint64_t();
    int64_t position = signed_bits(index);
    bool valid = relative ? position >= -(int64_t)length && position <= 0 :
        position >= 0 && (uint64_t)position <= length;
    int result = unique ? rt_insert_header_list(NULL, &list, &source, index, relative ? RELATIVE : 0) :
                          rt_insert_static_header_list(NULL, &list, source, index, relative ? RELATIVE : 0);
    if (!valid || fails) {
        assert(result == (valid ? ERROR : PANIC) && failed == (valid ? E_MEMORY : P_INDEX));
        assert(source == original && list.length == length && list.allocation == (Allocation *)(void *)storage);
        if (length) assert(header_cell(list, 0) == first);
        if (length == 2) assert(header_cell(list, 1) == second);
    } else {
        size_t pos = (size_t)(relative ? position + (int64_t)length : position);
        assert(result == OK && !failed && list.length == length + 1);
        assert(list.allocation == (Allocation *)(void *)(moves ? relocated : storage));
        assert(source == (unique ? NULL : original) && header_cell(list, pos) == original);
        if (length) assert(header_cell(list, pos == 0 ? 1 : 0) == first);
        if (length == 2) assert(header_cell(list, pos <= 1 ? 2 : 1) == second);
    }
    return 0;
}
