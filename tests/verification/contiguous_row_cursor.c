#include "../../runtime/runtime.h"
#include <assert.h>

extern uint32_t nondet_uint(void);

int main(void) {
    uint32_t total = nondet_uint(), first = nondet_uint(), offset = nondet_uint();
    __ESBMC_assume(total <= MAX_STACK && first <= total && offset <= total - first);
    Value row = {.stride = row_cursor(first)};
    assert(borrowed_rows(row));
    assert(first_row(row) == first);
    assert((uint32_t)row.stride == 0);
    row.stride = row_cursor(first_row(row) + offset);
    assert(borrowed_rows(row));
    assert(first_row(row) == first + offset);
    assert(first_row(row) <= total);
    assert(contiguous_view_width(LIST) == 1);
    unsigned depth = nondet_uint();
    __ESBMC_assume(depth > 0 && depth < MAX_LIST_DEPTH);
    Type nested = LIST | (depth * LIST_LEVEL);
    assert(contiguous_view_width(nested) == sizeof(Value));
    assert(contiguous_view_width(LIST | I32) == 4);
    assert(contiguous_view_width(UTF16) == 2);
    assert(contiguous_view_width(STR) == 1);
    return 0;
}
