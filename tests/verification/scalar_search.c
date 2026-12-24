#include "scalar_cell.h"
#include <assert.h>

extern int8_t nondet_int8_t(void);
extern unsigned nondet_uint(void);
#ifndef SEARCH_CELLS
#define SEARCH_CELLS 4
#endif

int main(void) {
    int8_t values[SEARCH_CELLS], needle = nondet_int8_t();
    unsigned count = nondet_uint(), start = nondet_uint();
    if (start > SEARCH_CELLS || count > SEARCH_CELLS - start) return 0;
    for (unsigned i = 0; i < SEARCH_CELLS; ++i) values[i] = nondet_int8_t();
    const unsigned char *p = (const unsigned char *)(values + start);
    int64_t first = -1;
    uint64_t matches = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned at = start + i;
        assert(at < SEARCH_CELLS);
        if (values[at] == needle) {
            if (first < 0) first = (int64_t)i;
            ++matches;
        }
    }
    assert(scalar_index(p, count, (uint64_t)needle, I8) == first);
    assert(scalar_count(p, count, (uint64_t)needle, I8) == matches);
    if (count) {
        int8_t low = values[start], high = low;
        for (unsigned i = 1; i < count; ++i) {
            unsigned at = start + i;
            if (values[at] < low) low = values[at];
            if (values[at] > high) high = values[at];
        }
        assert(scalar_extreme(p, count, I8, false) == (uint64_t)low);
        assert(scalar_extreme(p, count, I8, true) == (uint64_t)high);
    }
    return 0;
}
