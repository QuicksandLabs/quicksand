#include "unit_scale.h"
#include <assert.h>

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);

int main(void) {
    uint64_t q = nondet_uint64_t(), r = nondet_uint64_t(), d = nondet_uint64_t();
    uint64_t limit = nondet_uint64_t(), untouched = nondet_uint64_t(), result = untouched;
    bool sign = nondet_bool();
    unsigned mode = nondet_unsigned();
    __ESBMC_assume(d && r < d && mode <= UNIT_ROUND);
    __uint128_t twice = (__uint128_t)r * 2;
    bool increment = mode == UNIT_FLOOR ? sign && r != 0 :
                     mode == UNIT_ROUND && (twice > d || (twice == d && (q & 1)));
    __uint128_t wanted = (__uint128_t)q + increment;
    bool expected = (mode != UNIT_EXACT || !r) && wanted <= limit;
    bool actual = unit_rounded_magnitude(q, r, d, limit, sign, mode, &result);
    assert(actual == expected);
    if (actual) {
        assert((__uint128_t)result == wanted);
        assert(result <= limit);
        if (mode == UNIT_ROUND && twice == d) assert(!(result & 1));
    } else assert(result == untouched);
}
