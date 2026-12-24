#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list.c"

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);

static _Alignas(uintptr_t) unsigned char headers[3][sizeof(Allocation) + 16];
static unsigned drops[2];
static Reason failed;

void release_unique_whole_text(unsigned char *header) {
    unsigned id = 0;
    while (id < 2 && header != ((Allocation *)(void *)headers[id])->data) ++id;
    assert(id < 2 && !drops[id]);
    ++drops[id];
}

int rt_fail_code(State *state, Reason problem) {
    (void)state;
    assert(problem == P_INDEX);
    failed = problem;
    return PANIC;
}

int main(void) {
    _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 2 * sizeof(uintptr_t)] = {0};
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = 2};
    unsigned char *before[2];
    for (unsigned j = 0; j < 2; ++j) {
        before[j] = ((Allocation *)(void *)headers[j])->data;
        header_cells(list)[j] = before[j];
    }
    unsigned char *fresh = ((Allocation *)(void *)headers[2])->data;
    unsigned char *source = fresh;
    uint64_t index = nondet_uint64_t();
    bool relative = nondet_unsigned() % 2;
    int64_t position = signed_bits(index);
    bool valid = relative ? position >= -2 && position < 0 : position >= 0 && position < 2;
    int status = rt_set_header_list(NULL, &list, &source, index, relative ? RELATIVE : 0);
    assert(list.length == 2 && list.allocation == (Allocation *)(void *)storage);
    if (valid) {
        unsigned pos = (unsigned)(relative ? position + 2 : position);
        assert(status == OK && !failed && !source);
        assert(header_cell(list, pos) == fresh && header_cell(list, 1 - pos) == before[1 - pos]);
        assert(drops[pos] == 1 && drops[1 - pos] == 0);
    } else {
        assert(status == PANIC && failed == P_INDEX && source == fresh);
        assert(header_cell(list, 0) == before[0] && header_cell(list, 1) == before[1]);
        assert(!drops[0] && !drops[1]);
    }
    return 0;
}
