#include "scalar_cell.h"
#include <assert.h>

extern int8_t nondet_int8_t(void);
extern unsigned nondet_uint(void);
#ifndef COMPARE_CELLS
#define COMPARE_CELLS 4
#endif

int main(void) {
    int8_t a[COMPARE_CELLS], b[COMPARE_CELLS];
    unsigned na = nondet_uint(), nb = nondet_uint();
    unsigned first_a = nondet_uint(), first_b = nondet_uint();
    if (first_a > COMPARE_CELLS || first_b > COMPARE_CELLS ||
        na > COMPARE_CELLS - first_a || nb > COMPARE_CELLS - first_b) return 0;
    for (unsigned i = 0; i < COMPARE_CELLS; ++i) {
        a[i] = nondet_int8_t();
        b[i] = nondet_int8_t();
    }
    unsigned common = na < nb ? na : nb;
    int expected = 0;
    for (unsigned i = 0; i < common; ++i) {
        unsigned ia = first_a + i;
        unsigned ib = first_b + i;
        assert(ia < COMPARE_CELLS && ib < COMPARE_CELLS);
        if (a[ia] < b[ib]) { expected = -1; break; }
        if (a[ia] > b[ib]) { expected = 1; break; }
    }
    if (!expected) expected = (na > nb) - (na < nb);
    int actual = scalar_span_order((const unsigned char *)(a + first_a), na,
                                   (const unsigned char *)(b + first_b), nb,
                                   I8);
    assert(actual == expected);
    return 0;
}
