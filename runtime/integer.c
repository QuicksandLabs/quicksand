#include "runtime.h"
#include "native_integer.h"

int rt_pow_mod(State *s, Value *dst, Value *base, Value *exponent, unsigned info, Value *modulus) {
    uint64_t result;
    Reason problem = modular_power(info & 255, base->bits, exponent->bits, modulus->bits, &result);
    if (problem) return failure(s, problem);
    replace(dst, number(result));
    return OK;
}
