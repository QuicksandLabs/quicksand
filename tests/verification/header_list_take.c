#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list_take.c"

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);

static _Alignas(uintptr_t) unsigned char headers[3][sizeof(Allocation) + 16];
static unsigned drops;
static Reason failed;

void release_unique_whole_text(unsigned char *header) {
    assert(header == ((Allocation *)(void *)headers[2])->data);
    assert(!drops);
    ++drops;
}

int rt_fail_code(State *state, Reason problem) {
    (void)state;
    assert(problem == P_INDEX);
    failed = problem;
    return PANIC;
}

int main(void) {
    _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 2 * sizeof(uintptr_t)] = {0};
    size_t length = nondet_unsigned() % 3;
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = length};
    unsigned char *before[2];
    for (unsigned j = 0; j < 2; ++j) {
        before[j] = ((Allocation *)(void *)headers[j])->data;
        header_cells(list)[j] = before[j];
    }
    unsigned char *previous = ((Allocation *)(void *)headers[2])->data, *dst = previous;
    uint64_t index = nondet_uint64_t();
    bool relative = nondet_unsigned() % 2, pop = nondet_unsigned() % 2, unique = nondet_unsigned() % 2;
    int64_t position = signed_bits(index);
    bool valid = pop ? length != 0 : relative ? position >= -(int64_t)length && position < 0 :
        position >= 0 && (uint64_t)position < length;
    int status = pop ? (unique ? rt_pop_header_list(NULL, &list, &dst) : rt_pop_static_header_list(NULL, &list, &dst)) :
        (unique ? rt_remove_header_list(NULL, &list, &dst, index, relative ? RELATIVE : 0) :
                  rt_remove_static_header_list(NULL, &list, &dst, index, relative ? RELATIVE : 0));
    assert(list.allocation == (Allocation *)(void *)storage);
    if (valid) {
        size_t pos = pop ? length - 1 : (size_t)(relative ? position + (int64_t)length : position);
        assert(status == OK && !failed && list.length == length - 1);
        assert(dst == before[pos] && drops == (unsigned)unique);
        for (size_t j = 0; j < list.length; ++j)
            assert(header_cell(list, j) == before[j + (j >= pos)]);
    } else {
        assert(status == PANIC && failed == P_INDEX && dst == previous && !drops);
        assert(list.length == length);
        for (size_t j = 0; j < length; ++j) assert(header_cell(list, j) == before[j]);
    }
    return 0;
}
