#include "unit_parse.h"
#include <stdbool.h>
#include <assert.h>

#ifndef UNIT_CELLS
#define UNIT_CELLS 4
#endif
extern unsigned nondet_unsigned(void);
extern unsigned char nondet_uchar(void);

int main(void) {
    unsigned char source[2 * UNIT_CELLS], suffix[2 * UNIT_CELLS];
    for (unsigned j = 0; j < sizeof(source); ++j) {
        source[j] = nondet_uchar();
        suffix[j] = nondet_uchar();
    }
    unsigned count = nondet_unsigned(), units = nondet_unsigned();
    unsigned first = nondet_unsigned(), suffix_first = nondet_unsigned();
    __ESBMC_assume(count <= UNIT_CELLS && units <= UNIT_CELLS);
    __ESBMC_assume(first <= sizeof(source) && count <= sizeof(source) - first);
    __ESBMC_assume(suffix_first <= sizeof(suffix) && units <= sizeof(suffix) - suffix_first);
    int64_t actual = unit_prefix_length(source + first, count, suffix + suffix_first, units);
    bool matches = count > units;
    if (matches) for (unsigned k = 0; k < units; ++k) {
        unsigned at = first + count - units + k;
        unsigned sat = suffix_first + k;
        if (source[at] != suffix[sat]) matches = false;
    }
    assert(actual == (matches ? (int64_t)(count - units) : -1));
    if (actual >= 0) assert(actual > 0 && actual + units == count);
    assert(unit_prefix_length(source, 1, suffix, -1) == -1);
}
