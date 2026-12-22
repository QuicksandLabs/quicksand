#include "unit_parse.h"
#include <stdbool.h>
#include <assert.h>

#ifndef UNIT_CELLS
#define UNIT_CELLS 4
#endif
extern unsigned nondet_unsigned(void);
extern unsigned char nondet_uchar(void);
extern bool nondet_bool(void);

int main(void) {
    unsigned char source[2 * UNIT_CELLS], suffix[2 * UNIT_CELLS];
    for (unsigned j = 0; j < sizeof(source); ++j) {
        source[j] = nondet_uchar();
        suffix[j] = nondet_uchar();
    }
    unsigned count = nondet_unsigned(), units = nondet_unsigned();
    unsigned gap = nondet_unsigned(), suffix_gap = nondet_unsigned();
    __ESBMC_assume(count <= UNIT_CELLS && units <= UNIT_CELLS);
    __ESBMC_assume(gap >= 1 && gap <= 2 && suffix_gap >= 1 && suffix_gap <= 2);
    bool reverse = nondet_bool(), suffix_reverse = nondet_bool();
    int64_t stride = reverse ? -(int64_t)gap : (int64_t)gap;
    int64_t suffix_stride = suffix_reverse ? -(int64_t)suffix_gap : (int64_t)suffix_gap;
    unsigned first = reverse && count ? (count - 1) * gap : 0;
    unsigned suffix_first = suffix_reverse && units ? (units - 1) * suffix_gap : 0;
    int64_t actual = unit_prefix_length(source + first, count, stride,
                                         suffix + suffix_first, units, suffix_stride);
    bool matches = count > units;
    if (matches) for (unsigned k = 0; k < units; ++k) {
        unsigned at = reverse ? (units - 1 - k) * gap : (count - units + k) * gap;
        unsigned sat = suffix_reverse ? (units - 1 - k) * suffix_gap : k * suffix_gap;
        if (source[at] != suffix[sat]) matches = false;
    }
    assert(actual == (matches ? (int64_t)(count - units) : -1));
    if (actual >= 0) assert(actual > 0 && actual + units == count);
    assert(unit_prefix_length(source, 1, 1, suffix, -1, 1) == -1);
}
