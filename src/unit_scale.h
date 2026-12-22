#ifndef QS_UNIT_SCALE_H
#define QS_UNIT_SCALE_H

#include "numeric.h"

enum { UNIT_EXACT, UNIT_FLOOR, UNIT_ROUND };

static inline bool unit_quotient(uint64_t magnitude, uint64_t n, uint64_t d, uint64_t *q, uint64_t *r) {
    __uint128_t product = (__uint128_t)magnitude * n;
    uint64_t high = (uint64_t)(product >> 64), low = (uint64_t)product;
    if (high >= d) return false;
#if defined(__x86_64__) && !defined(__FRAMAC__)
    __asm__ volatile("divq %4" : "=a"(*q), "=d"(*r) : "0"(low), "1"(high), "r"(d) : "cc");
#else
    if (!high) {
        *q = low / d;
        *r = low % d;
        return true;
    }
    uint64_t result = 0;
    for (unsigned i = 64; i; --i) {
        bool carry = high >> 63;
        high = (high << 1) | ((low >> (i - 1)) & 1u);
        if (carry || high >= d) {
            high -= d;
            result |= UINT64_C(1) << (i - 1);
        }
    }
    *q = result;
    *r = high;
#endif
    return true;
}

static inline bool unit_scale_real_bits(Type scalar, uint64_t bits, uint64_t n, uint64_t d,
                                        unsigned mode, uint64_t *out) {
    double value = real_bits(bits) * ((double)n / (double)d);
    if (mode && value > -0x1p52 && value < 0x1p52) {
        int64_t whole = (int64_t)value;
        double fraction = value - (double)whole;
        if (mode == UNIT_FLOOR && fraction < 0) --whole;
        if (mode == UNIT_ROUND) {
            double distance = fraction < 0 ? -fraction : fraction;
            if (distance > 0.5 || (distance == 0.5 && (whole & 1))) whole += value < 0 ? -1 : 1;
        }
        value = whole ? (double)whole : real_bits(bits & (UINT64_C(1) << 63));
    }
    *out = bits_real(scalar == F32 ? (double)(float)value : value);
    return true;
}

static inline bool unit_rounded_magnitude(uint64_t q, uint64_t r, uint64_t d, uint64_t limit,
                                          bool sign, unsigned mode, uint64_t *out) {
    if (r && mode == UNIT_EXACT) return false;
    bool up = mode == UNIT_FLOOR ? sign && r : r > d - r || (r == d - r && (q & 1));
    if (q > limit || (q == limit && up)) return false;
    *out = q + up;
    return true;
}

static inline bool unit_scale_integer_bits(Type scalar, uint64_t bits, uint64_t n, uint64_t d,
                                           unsigned mode, uint64_t *out) {
    bool sign = negative(scalar, bits);
    uint64_t q, r;
    if (!unit_quotient(sign ? -bits : bits, n, d, &q, &r)) return false;
    uint64_t limit = sign ? negative_limit(scalar) : maximum(scalar);
    if (!unit_rounded_magnitude(q, r, d, limit, sign, mode, &q)) return false;
    *out = sign ? -q : q;
    return true;
}

static inline bool unit_scale_bits(Type scalar, uint64_t bits, uint64_t n, uint64_t d,
                                   unsigned mode, uint64_t *out) {
    return floating(scalar) ? unit_scale_real_bits(scalar, bits, n, d, mode, out) :
                              unit_scale_integer_bits(scalar, bits, n, d, mode, out);
}

#endif
