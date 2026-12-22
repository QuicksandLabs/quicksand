#ifndef QS_NUMERIC_H
#define QS_NUMERIC_H

#include "types.h"

typedef enum {
    VALID, OVERFLOW, ZERO_DIVISOR, SHIFT_RANGE, CAST_RANGE
} Fault;

static inline int64_t signed_bits(uint64_t x) {
    int64_t v;
    __builtin_memcpy(&v, &x, sizeof(v));
    return v;
}

static inline double real_bits(uint64_t x) {
    double v;
    __builtin_memcpy(&v, &x, sizeof(v));
    return v;
}

static inline uint64_t bits_real(double x) {
    uint64_t v;
    __builtin_memcpy(&v, &x, sizeof(v));
    return v;
}

static inline uint64_t normalize(Type type, uint64_t bits) {
    unsigned n = width(type);
    if (n == 64) return bits;
    uint64_t mask = (UINT64_C(1) << n) - 1;
    bits &= mask;
    if (!unsigned_type(type) && bits >> (n - 1)) bits |= ~mask;
    return bits;
}

static inline bool negative(Type t, uint64_t value) {
    return !unsigned_type(t) && signed_bits(value) < 0;
}

static inline double as_real(Type t, uint64_t x) {
    if (floating(t)) return real_bits(x);
    return unsigned_type(t) ? (double)x : (double)signed_bits(x);
}

static inline Fault convert_bits(Type from, Type to, uint64_t x, uint64_t *output) {
    from = unqualified(from);
    to = unqualified(to);
    if (floating(to)) {
        double f = as_real(from, x);
        if (to == F32) {
            if (floating(from)) f = (float)f;
            else f = unsigned_type(from) ? (float)x : (float)signed_bits(x);
        }
        *output = bits_real(f);
        return VALID;
    }
    if (floating(from)) {
        double f = real_bits(x);
        if (!(f >= -0x1p63 && f < 0x1p64)) return CAST_RANGE;
        if (f < 0) {
            x = (uint64_t)(int64_t)f;
            from = I64;
        } else {
            x = (uint64_t)f;
            from = U64;
        }
    }
    if (!(to & WRAP)) {
        if (negative(from, x) ? -x > negative_limit(to) : x > maximum(to)) return CAST_RANGE;
    }
    *output = normalize(to, x);
    return VALID;
}

static inline double floor_real(double value) {
    if (!(value > -0x1p52 && value < 0x1p52) || value == 0) return value;
    double truncated = (double)(int64_t)value;
    return truncated - (truncated > value);
}

static inline double remainder_real(double a, double b) {
    double r = __builtin_fabs(a);
    double divisor = __builtin_fabs(b);
    double step = divisor;
    while (step <= r / 2 && step < r) step *= 2;
    for (;;) {
        if (r >= step) r -= step;
        if (step == divisor) break;
        step /= 2;
    }
    if (r && (a < 0) != (b < 0)) r = divisor - r;
    return b < 0 ? -r : r;
}

static inline Fault real_math(Type t, Operator op, double a, double b, uint64_t *out) {
    double result;
    switch (op) {
    case ADD: result = a + b; break;
    case SUB: result = a - b; break;
    case MUL: result = a * b; break;
    case DIV: result = t == F32 ? (float)a / (float)b : a / b; break;
    case FLOOR_DIV: case MOD:
        if (!b) return ZERO_DIVISOR;
        if (!__builtin_isfinite(a) || !__builtin_isfinite(b)) result = __builtin_nan("");
        else if (op == MOD) result = remainder_real(a, b);
        else result = floor_real(t == F32 ? (float)a / (float)b : a / b);
        break;
    case NEG: result = -a; break;
    default: result = a; break;
    }
    *out = bits_real(t == F32 ? (double)(float)result : result);
    return VALID;
}

static inline Fault calculate(Type t, Operator op, uint64_t x, uint64_t y, uint64_t *out) {
    t = unqualified(t);
    if (floating(t)) return real_math(t, op, real_bits(x), real_bits(y), out);
    bool wrap = (t & WRAP) != 0;
    bool uns = unsigned_type(t);
    bool overflow = false;
    int64_t a = signed_bits(x), b = signed_bits(y), r = 0;
    uint64_t u = x;
    switch (op) {
    case ADD:
        if (uns) overflow = __builtin_add_overflow(x, y, &u);
        else overflow = __builtin_add_overflow(a, b, &r);
        break;
    case SUB: case NEG:
        if (op == NEG) {
            y = x;
            b = a;
            x = 0;
            a = 0;
        }
        if (uns) overflow = __builtin_sub_overflow(x, y, &u);
        else overflow = __builtin_sub_overflow(a, b, &r);
        break;
    case MUL:
        if (uns) overflow = __builtin_mul_overflow(x, y, &u);
        else overflow = __builtin_mul_overflow(a, b, &r);
        break;
    case DIV:
        if (!y) return ZERO_DIVISOR;
        *out = bits_real(width(t) <= 16 ? (double)(float)(as_real(t, x) / as_real(t, y)) :
                                         as_real(t, x) / as_real(t, y));
        return VALID;
    case FLOOR_DIV: case MOD:
        if (!y) return ZERO_DIVISOR;
        if (uns) u = op == MOD ? x % y : x / y;
        else if (a == INT64_MIN && b == -1) {
            overflow = op != MOD;
            r = op == MOD ? 0 : INT64_MIN;
        } else {
            int64_t rem = a % b;
            bool adjust = rem && (a < 0) != (b < 0);
            r = op == MOD ? (adjust ? rem + b : rem) : a / b - adjust;
        }
        break;
    case LEFT: case RIGHT: {
        if (!wrap && y >= width(t)) return SHIFT_RANGE;
        unsigned n = y & (width(t) - 1);
        if (op == RIGHT) {
            u = x >> n;
            if (!uns && a < 0 && n) u |= UINT64_MAX << (64 - n);
        } else {
            u = x << n;
            if (!wrap && n) {
                overflow = negative(t, x) ? -x > (negative_limit(t) >> n) : x > (maximum(t) >> n);
            }
        }
        r = signed_bits(u);
        break;
    }
    case BIT_AND: u = x & y; r = signed_bits(u); break;
    case BIT_OR: u = x | y; r = signed_bits(u); break;
    case BIT_XOR: u = x ^ y; r = signed_bits(u); break;
    case INVERT: *out = normalize(t, ~x); return VALID;
    case NOT: *out = !x; return VALID;
    case POS: *out = x; return VALID;
    default: return CAST_RANGE;
    }
    uint64_t bits = uns ? u : (uint64_t)r;
    *out = normalize(t, bits);
    return !wrap && (overflow || bits != *out) ? OVERFLOW : VALID;
}

#ifdef QS_INLINE_SCALAR_COMPARE
__attribute__((always_inline))
#endif
static inline int compare_numbers(Type t, uint64_t x, uint64_t y) {
    if (floating(t)) {
        double a = real_bits(x), b = real_bits(y);
        if (a != a || b != b) return 2;
        return (a > b) - (a < b);
    }
    if (unsigned_type(t)) return (x > y) - (x < y);
    return (signed_bits(x) > signed_bits(y)) - (signed_bits(x) < signed_bits(y));
}

static inline bool relation(Operator op, int result) {
    if (result == 2) return op == NE;
    switch (op) {
    case EQ: return result == 0;
    case NE: return result != 0;
    case GT: return result > 0;
    case GE: return result >= 0;
    case LT: return result < 0;
    case LE: return result <= 0;
    default: return false;
    }
}

#endif
