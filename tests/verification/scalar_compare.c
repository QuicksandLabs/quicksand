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
    unsigned sa = 1 + nondet_uint() % 2, sb = 1 + nondet_uint() % 2;
    bool reverse_a = nondet_uint() % 2, reverse_b = nondet_uint() % 2;
    if (na > (COMPARE_CELLS + sa - 1) / sa || nb > (COMPARE_CELLS + sb - 1) / sb) return 0;
    for (unsigned i = 0; i < COMPARE_CELLS; ++i) {
        a[i] = nondet_int8_t();
        b[i] = nondet_int8_t();
    }
    unsigned first_a = reverse_a ? COMPARE_CELLS - 1 : 0;
    unsigned first_b = reverse_b ? COMPARE_CELLS - 1 : 0;
    unsigned common = na < nb ? na : nb;
    int expected = 0;
    for (unsigned i = 0; i < common; ++i) {
        unsigned ia = reverse_a ? first_a - i * sa : first_a + i * sa;
        unsigned ib = reverse_b ? first_b - i * sb : first_b + i * sb;
        assert(ia < COMPARE_CELLS && ib < COMPARE_CELLS);
        if (a[ia] < b[ib]) { expected = -1; break; }
        if (a[ia] > b[ib]) { expected = 1; break; }
    }
    if (!expected) expected = (na > nb) - (na < nb);
    int actual = scalar_span_order((const unsigned char *)(a + first_a), na,
                                   reverse_a ? -(int32_t)sa : (int32_t)sa,
                                   (const unsigned char *)(b + first_b), nb,
                                   reverse_b ? -(int32_t)sb : (int32_t)sb, I8);
    assert(actual == expected);
    return 0;
}
