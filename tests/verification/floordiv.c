#include "numeric.h"
#include <assert.h>

extern int8_t nondet_int8_t(void);

int main(void) {
    int64_t a = nondet_int8_t();
    int64_t b = nondet_int8_t();
    uint64_t quotient = 0, remainder = 0;
    Fault q = calculate(I8, FLOOR_DIV, (uint64_t)a, (uint64_t)b, &quotient);
    Fault r = calculate(I8, MOD, (uint64_t)a, (uint64_t)b, &remainder);
    if (!b) {
        assert(q == ZERO_DIVISOR && r == ZERO_DIVISOR);
        return 0;
    }
    assert(r == VALID);
    if (a == INT8_MIN && b == -1) {
        assert(q == OVERFLOW && !remainder);
        assert(calculate(I8 | WRAP, FLOOR_DIV, (uint64_t)a, (uint64_t)b, &quotient) == VALID);
        assert(signed_bits(quotient) == INT8_MIN);
        return 0;
    }
    assert(q == VALID);
    int64_t value = signed_bits(quotient), rest = signed_bits(remainder);
    assert(value >= INT8_MIN && value <= INT8_MAX);
    assert(b > 0 ? 0 <= rest && rest < b : b < rest && rest <= 0);
    assert((int)(int8_t)b * (int8_t)value + (int8_t)rest == a);
    return 0;
}
