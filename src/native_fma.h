#ifndef QS_NATIVE_FMA_H
#define QS_NATIVE_FMA_H

#include "numeric.h"

typedef struct {
    __uint128_t mantissa;
    int exponent;
    bool sign;
} FusedTerm;

static inline FusedTerm fused_term(uint64_t bits) {
    unsigned exponent = (unsigned)(bits >> 52) & 2047;
    uint64_t mantissa = bits & ((UINT64_C(1) << 52) - 1);
    if (exponent) mantissa |= UINT64_C(1) << 52;
    return (FusedTerm){mantissa, exponent ? (int)exponent - 1075 : -1074, bits >> 63};
}

static inline int fused_top(__uint128_t n) {
    uint64_t hi = (uint64_t)(n >> 64);
    return hi ? 127 - __builtin_clzll(hi) : 63 - __builtin_clzll((uint64_t)n);
}

static inline FusedTerm fused_add(FusedTerm a, FusedTerm b) {
    int ah = fused_top(a.mantissa), bh = fused_top(b.mantissa);
    a.mantissa <<= 126 - ah;
    a.exponent -= 126 - ah;
    b.mantissa <<= 126 - bh;
    b.exponent -= 126 - bh;
    if (b.exponent > a.exponent || (b.exponent == a.exponent && b.mantissa > a.mantissa)) {
        FusedTerm tmp = a;
        a = b;
        b = tmp;
    }
    int shift = a.exponent - b.exponent;
    if (shift >= 128) b.mantissa = 1;
    else if (shift) {
        bool sticky = (b.mantissa << (128 - shift)) != 0;
        b.mantissa = (b.mantissa >> shift) | sticky;
    }
    if (a.sign == b.sign) a.mantissa += b.mantissa;
    else a.mantissa -= b.mantissa;
    return a;
}

static inline uint64_t fused_round(__uint128_t n, int shift) {
    if (shift <= 0) return (uint64_t)(n << -shift);
    if (shift > 128) return 0;
    __uint128_t midpoint = (__uint128_t)1 << (shift - 1);
    if (shift == 128) return n > midpoint;
    __uint128_t tail = n & ((midpoint << 1) - 1);
    uint64_t rounded = (uint64_t)(n >> shift);
    return rounded + (tail > midpoint || (tail == midpoint && (rounded & 1)));
}

static inline uint64_t fused_bits(Type type, uint64_t x, uint64_t y, uint64_t z) {
    const uint64_t minus = UINT64_C(1) << 63;
    const uint64_t infinity = UINT64_C(0x7ff0000000000000);
    const uint64_t quiet = UINT64_C(1) << 51;
    uint64_t ax = x & ~minus, ay = y & ~minus, az = z & ~minus;
    if (ay > infinity) return y | quiet;
    if (ax > infinity) return x | quiet;
    if (az > infinity) return z | quiet;
    if (ax == infinity || ay == infinity) {
        uint64_t product = ((x ^ y) & minus) | infinity;
        if (!ax || !ay || (z ^ product) == minus) return minus | infinity | quiet;
        return product;
    }
    if (az == infinity) return z;
    if (!ax || !ay) return az ? z : (x ^ y) & z & minus;
    FusedTerm a = fused_term(x), b = fused_term(y);
    FusedTerm sum = {a.mantissa * b.mantissa, a.exponent + b.exponent, a.sign != b.sign};
    if (az) sum = fused_add(sum, fused_term(z));
    if (!sum.mantissa) return 0;
    bool single = unqualified(type) == F32;
    int precision = single ? 23 : 52;
    int bias = single ? 127 : 1023;
    int exponent = sum.exponent + fused_top(sum.mantissa);
    if (exponent < 1 - bias) exponent = 1 - bias;
    uint64_t rounded = fused_round(sum.mantissa, exponent - precision - sum.exponent);
    if (rounded == (UINT64_C(2) << precision)) {
        rounded >>= 1;
        ++exponent;
    }
    if (exponent > bias) return infinity | (sum.sign ? minus : 0);
    uint64_t result = ((uint64_t)(exponent + bias - 1) << precision) + rounded;
    if (single) {
        uint32_t raw = (uint32_t)result;
        float number;
        __builtin_memcpy(&number, &raw, sizeof(number));
        result = bits_real((double)number);
    }
    return result | (sum.sign ? minus : 0);
}

#endif
