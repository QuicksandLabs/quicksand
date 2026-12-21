#include "numeric.h"
#include "decimal_integer.h"
#include "native_fma.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static unsigned long cases;

static uint64_t random_bits(void) {
    static uint64_t x = UINT64_C(0x914669a34954c8d1);
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

static double random_single(void) {
    uint32_t bits = (uint32_t)random_bits();
    float value;
    __builtin_memcpy(&value, &bits, sizeof(bits));
    return value;
}

static void check_fused(Type type, double x, double y, double z) {
    double expected = type == F32 ? (double)fmaf((float)x, (float)y, (float)z) : fma(x, y, z);
    uint64_t actual = fused_bits(type, bits_real(x), bits_real(y), bits_real(z));
    assert(actual == bits_real(expected) || (isnan(real_bits(actual)) && isnan(expected)));
}

static void fused_operations(void) {
    const uint64_t left = UINT64_C(0x7ff8123456789012);
    const uint64_t right = UINT64_C(0xfff9234567890123);
    const uint64_t addend = UINT64_C(0x7ff3456789012345);
    assert(fused_bits(F64, left, right, addend) == right);
    assert(fused_bits(F64, left, 0, addend) == left);
    assert(fused_bits(F64, 0, 0, addend) == (addend | (UINT64_C(1) << 51)));
    const double values[] = {
        -INFINITY, -0x1.fffffffffffffp1023, -1.0, -0x1p-1074, -0.0, 0.0, 0x1p-1074,
        0x1p-1022, 0x1p-149, 0x1p-126, 0.5, 1.0, 0x1.0000000000001p0, 0x1.fffffep127,
        0x1.fffffffffffffp1023, INFINITY, NAN
    };
    size_t n = sizeof(values) / sizeof(*values);
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < n; ++j) {
            for (size_t k = 0; k < n; ++k) {
                check_fused(F64, values[i], values[j], values[k]);
                check_fused(F32, (float)values[i], (float)values[j], (float)values[k]);
            }
        }
    }
    for (unsigned i = 0; i < 250000; ++i) {
        double a = real_bits(random_bits()), b = real_bits(random_bits());
        check_fused(F64, a, b, real_bits(random_bits()));
        check_fused(F64, a, b, -(a * b));
        double x = random_single(), y = random_single();
        check_fused(F32, x, y, random_single());
        check_fused(F32, x, y, -(double)(float)(x * y));
    }
}

static void verify(Type t, Operator op, int x, int y, int expected) {
    uint64_t result = 0;
    Fault fault = calculate(t, op, (uint64_t)x, (uint64_t)y, &result);
    if ((op == MOD || op == FLOOR_DIV) && !y) {
        assert(fault == ZERO_DIVISOR);
    } else {
        int lo = unsigned_type(t) ? 0 : -128;
        bool fits = expected >= lo && expected < lo + 256;
        if (fits || (t & WRAP)) {
            assert(fault == VALID);
            assert(signed_bits(result) == lo + ((expected - lo) & 255));
        } else {
            assert(fault == OVERFLOW);
        }
    }
    ++cases;
}

static void exhaustive(Type t) {
    int lo = unsigned_type(t) ? 0 : -128;
    for (int a = lo; a < lo + 256; ++a) {
        for (int b = lo; b < lo + 256; ++b) {
            int quotient = b ? (int)floor((double)a / b) : 0;
            verify(t, ADD, a, b, a + b);
            verify(t, SUB, a, b, a - b);
            verify(t, MUL, a, b, a * b);
            verify(t, FLOOR_DIV, a, b, quotient);
            verify(t, MOD, a, b, a - b * quotient);
        }
    }
}

static void decimal_parsing(void) {
    char text[16];
    for (int n = -130; n <= 257; ++n) {
        int length = snprintf(text, sizeof(text), "%+d", n);
        assert(length > 0 && (size_t)length < sizeof(text));
        for (Type t = I8; t <= U8; ++t) {
            bool fits = t == I8 ? n >= -128 && n <= 127 : n >= 0 && n <= 255;
            uint64_t value = 42;
            assert(parse_decimal_integer((const unsigned char *)text, length, 1, t, &value) == fits);
            assert(value == (fits ? (uint64_t)n : 42));
        }
    }
    uint64_t value = 0;
    const unsigned char strided[] = {'3', 0, '2', 0, '1'};
    assert(parse_decimal_integer(strided + 4, 3, -2, I32, &value) && value == 123);
    assert(parse_decimal_integer((const unsigned char *)"-9223372036854775808", 20, 1, I64, &value));
    assert(value == UINT64_C(1) << 63);
    assert(parse_decimal_integer((const unsigned char *)"18446744073709551615", 20, 1, U64, &value));
    assert(value == UINT64_MAX);
    assert(!parse_decimal_integer((const unsigned char *)"18446744073709551616", 20, 1, U64, &value));
    assert(value == UINT64_MAX);
}

int main(void) {
    decimal_parsing();
    fused_operations();
    exhaustive(I8);
    exhaustive(U8);
    exhaustive(WRAP | I8);
    exhaustive(WRAP | U8);
    uint64_t r = 0;
    for (Type t = I8; t <= I64; t += 2) {
        uint64_t min = -negative_limit(t);
        assert(calculate(t, FLOOR_DIV, min, UINT64_MAX, &r) == OVERFLOW);
        assert(calculate(t | WRAP, FLOOR_DIV, min, UINT64_MAX, &r) == VALID && r == min);
        assert(calculate(t, MOD, min, UINT64_MAX, &r) == VALID && !r);
        assert(calculate(t, NEG, min, 0, &r) == OVERFLOW);
        assert(calculate(t, LEFT, 1, width(t), &r) == SHIFT_RANGE);
        assert(calculate(t | WRAP, LEFT, 1, width(t), &r) == VALID && r == 1);
        assert(calculate(t, RIGHT, min, width(t) - 1, &r) == VALID && r == UINT64_MAX);
        assert(calculate(t, DIV, 1, 0, &r) == ZERO_DIVISOR);
    }
    assert(convert_bits(F64, I64, bits_real(NAN), &r) == CAST_RANGE);
    assert(convert_bits(F64, I64, bits_real(INFINITY), &r) == CAST_RANGE);
    assert(convert_bits(F64, U64, bits_real(0x1p64), &r) == CAST_RANGE);
    assert(convert_bits(F64, I64, bits_real(-0x1p63), &r) == VALID && r == (UINT64_C(1) << 63));
    assert(convert_bits(U64, I64, UINT64_MAX, &r) == CAST_RANGE);
    assert(convert_bits(I64, U64, UINT64_MAX, &r) == CAST_RANGE);
    assert(convert_bits(I64, WRAP | U8, UINT64_MAX, &r) == VALID && r == 255);
    assert(real_math(F64, MOD, 7.25, -2, &r) == VALID && real_bits(r) == -0.75);
    assert(real_math(F64, FLOOR_DIV, -7.25, 2, &r) == VALID && real_bits(r) == -4);
    assert(real_math(F64, MOD, 1.0, 0x1p-1074, &r) == VALID && real_bits(r) == 0);
    printf("%lu exhaustive byte arithmetic cases passed\n", cases);
}
