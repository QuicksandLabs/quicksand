#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list_insert.c"

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 3 * sizeof(uintptr_t)];
static _Alignas(uintptr_t) unsigned char relocated[sizeof(Allocation) + 3 * sizeof(uintptr_t)];
static unsigned char headers[3][16];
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
        for (size_t j = 0; j < list->length; ++j)
            ((HeaderCell *)(void *)fresh->data)[j] = header_cell(*list, j);
        list->allocation = fresh;
    }
    return OK;
}

int main(void) {
    size_t length = nondet_unsigned() % 3;
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = length};
    unsigned char *before[2] = {headers[0], headers[1]};
    for (unsigned j = 0; j < 2; ++j) header_cells(list)[j] = before[j];
    unsigned char *source = nondet_unsigned() % 2 ? headers[2] : NULL;
    unsigned char *original = source;
    bool unique = nondet_unsigned() % 2, relative = nondet_unsigned() % 2;
    fails = nondet_unsigned() % 2;
    moves = nondet_unsigned() % 2;
    uint64_t index = nondet_uint64_t();
    int64_t position = signed_bits(index);
    bool valid = relative ? position >= -(int64_t)length && position <= 0 :
        position >= 0 && (uint64_t)position <= length;
    int result = unique ? rt_insert_header_list(NULL, &list, &source, index, relative ? RELATIVE : 0) :
                          rt_insert_static_header_list(NULL, &list, source, index, relative ? RELATIVE : 0);
    if (!valid || fails) {
        assert(result == (valid ? ERROR : PANIC) && failed == (valid ? E_MEMORY : P_INDEX));
        assert(source == original && list.length == length && list.allocation == (Allocation *)(void *)storage);
        for (size_t j = 0; j < length; ++j) assert(header_cell(list, j) == before[j]);
    } else {
        size_t pos = (size_t)(relative ? position + (int64_t)length : position);
        assert(result == OK && !failed && list.length == length + 1);
        assert(list.allocation == (Allocation *)(void *)(moves ? relocated : storage));
        assert(source == (unique ? NULL : original) && header_cell(list, pos) == original);
        for (size_t j = 0; j < length; ++j)
            assert(header_cell(list, j + (j >= pos)) == before[j]);
    }
    return 0;
}
