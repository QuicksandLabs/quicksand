#include "text_result.h"
#include <assert.h>

extern unsigned nondet_uint(void);
extern bool nondet_bool(void);

int main(void) {
    unsigned kinds = nondet_uint() & 15;
    bool blocked = nondet_bool();
    unsigned next = result_storage_kind(kinds, blocked);
    if (!blocked && kinds == RESULT_STATIC) assert(next == RESULT_STATIC);
    else if (!blocked && (kinds == RESULT_OWNED || kinds == (RESULT_OWNED | RESULT_GROW))) assert(next == RESULT_OWNED);
    else if (!blocked && kinds == RESULT_SLICE) assert(next == RESULT_SLICE);
    else assert(next == 0);
    unsigned previous = 1u << (nondet_uint() % 4);
    if (previous == RESULT_GROW) previous = 0;
    unsigned merged = merge_result_kind(previous, next);
    assert(merged == (previous == 0 || previous == next ? next : 0));
    if (merged == RESULT_STATIC) assert(!blocked && kinds == RESULT_STATIC);
    if (merged == RESULT_OWNED) assert(!blocked && (kinds == RESULT_OWNED || kinds == (RESULT_OWNED | RESULT_GROW)));
    if (merged == RESULT_SLICE) assert(!blocked && kinds == RESULT_SLICE);
    return 0;
}
