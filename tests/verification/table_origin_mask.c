#include "table_origin_mask.h"
#include <assert.h>

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);

int main(void) {
    uint64_t left = nondet_uint64_t(), right = nondet_uint64_t();
    unsigned parameter = nondet_unsigned();
    uint64_t joined = table_origin_join(left, right);
    assert((joined & left) == left);
    assert((joined & right) == right);
    assert(table_origin_has(joined, parameter) ==
           (table_origin_has(left, parameter) || table_origin_has(right, parameter)));
    if (parameter < 64) {
        uint64_t bit = table_origin_bit(parameter);
        assert(bit != 0);
        assert(table_origin_has(table_origin_join(joined, bit), parameter));
    } else assert(table_origin_bit(parameter) == 0);
}
