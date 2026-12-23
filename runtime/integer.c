#include "runtime.h"
#include "native_integer.h"

ScalarNumber rt_pow_mod_native(State *s, uint64_t base, uint64_t exponent, uint64_t modulus, unsigned info) {
    ScalarNumber result = {0};
    result.reason = modular_power(info & 255, base, exponent, modulus, &result.bits);
    if (result.reason) failure(s, result.reason);
    return result;
}
