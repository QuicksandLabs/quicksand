#ifndef QS_NATIVE_INTEGER_H
#define QS_NATIVE_INTEGER_H

#include "numeric.h"

static inline uint64_t modular_product(uint64_t a, uint64_t b, uint64_t modulus) {
    uint64_t quotient, remainder;
    __asm__("mulq %3\n\tdivq %4" : "=&a"(quotient), "=&d"(remainder) :
            "0"(a), "r"(b), "r"(modulus) : "cc");
    return remainder;
}

static inline Reason modular_power(Type type, uint64_t base, uint64_t exponent,
                                   uint64_t modulus, uint64_t *out) {
    if (!modulus) return P_ZERO;
    if (negative(type, exponent)) return R_ABSENT;
    uint64_t divisor = negative(type, modulus) ? -modulus : modulus;
    uint64_t factor = (negative(type, base) ? -base : base) % divisor;
    if (negative(type, base) && factor) factor = divisor - factor;
    uint64_t result = divisor != 1;
    while (exponent) {
        if (exponent & 1) result = modular_product(result, factor, divisor);
        exponent >>= 1;
        if (exponent) factor = modular_product(factor, factor, divisor);
    }
    *out = negative(type, modulus) && result ? result - divisor : result;
    return R_OK;
}

#endif
