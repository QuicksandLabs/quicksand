#include "numeric.h"
#include "number_text.h"

size_t decimal(char *dest, uint64_t value, bool negative) {
    size_t n = 0;
    if (negative) dest[n++] = '-';
    size_t start = n;
    do {
        dest[n++] = '0' + value % 10;
        value /= 10;
    } while (value);
    for (size_t i = 0; i < (n - start) / 2; ++i) {
        char c = dest[start + i];
        dest[start + i] = dest[n - i - 1];
        dest[n - i - 1] = c;
    }
    return n;
}

typedef struct {
    unsigned char digits[800];
    int count, point;
} Decimal;

static void expand(Decimal *v, uint64_t significand, int power) {
    enum { BASE = 1000000000 };
    uint32_t limbs[89];
    int length = 0;
    while (significand) {
        limbs[length++] = (uint32_t)(significand % BASE);
        significand /= BASE;
    }
    int steps = power < 0 ? -power : power;
    int batch = power < 0 ? 12 : 29;
    while (steps) {
        int width = steps < batch ? steps : batch;
        steps -= width;
        uint32_t scale;
        if (power >= 0) scale = 1u << width;
        else if (width == batch) scale = 244140625;
        else {
            scale = 1;
            for (int j = 0; j < width; ++j) scale *= 5;
        }
        uint64_t carry = 0;
        for (int i = 0; i < length; ++i) {
            uint64_t product = (uint64_t)limbs[i] * scale + carry;
            limbs[i] = (uint32_t)(product % BASE);
            carry = product / BASE;
        }
        if (carry) limbs[length++] = (uint32_t)carry;
    }
    v->count = 0;
    for (int i = 0; i < length; ++i) {
        uint32_t limb = limbs[i];
        for (int j = 0; j < 9 && (limb || i + 1 < length); ++j) {
            v->digits[v->count++] = (unsigned char)(limb % 10);
            limb /= 10;
        }
    }
    v->point = v->count + (power < 0 ? power : 0);
}

static int digit_at(const Decimal *v, int offset) {
    return offset < v->count ? v->digits[v->count - 1 - offset] : 0;
}

static int compare_decimal(uint64_t number, int exponent, const Decimal *v) {
    char buf[24];
    int n = (int)decimal(buf, number, false);
    if (n + exponent != v->point) return n + exponent < v->point ? -1 : 1;
    for (int i = 0; i < v->count || i < n; ++i) {
        int a = i < n ? buf[i] - '0' : 0;
        int b = digit_at(v, i);
        if (a != b) return a < b ? -1 : 1;
    }
    return 0;
}

static size_t shortest(char *digits, int *point, double value, bool single) {
    uint64_t raw = bits_real(value);
    uint64_t significand = raw & ((UINT64_C(1) << 52) - 1);
    int exponent = (int)(raw >> 52);
    if (exponent) significand |= UINT64_C(1) << 52;
    int power = (exponent ? exponent : 1) - 1075;
    int fraction = single ? 23 : 52;
    if (single) {
        int shift = power < -178 ? -149 - power : 29;
        power += shift;
        significand >>= shift;
    }
    bool even = !(significand & 1);
    bool asymmetric = significand == (UINT64_C(1) << fraction) && power > (single ? -149 : -1074);
    Decimal exact, lower, upper;
    expand(&exact, significand, power);
    expand(&lower, significand * 4 - (asymmetric ? 1 : 2), power - 2);
    expand(&upper, significand * 4 + 2, power - 2);
    uint64_t prefix = 0;
    for (int i = 0; i < 17; ++i) {
        prefix = prefix * 10 + digit_at(&exact, i);
        int e = exact.point - i - 1;
        int down = compare_decimal(prefix, e, &lower);
        int up = compare_decimal(prefix + 1, e, &upper);
        bool low_ok = down > 0 || (even && !down);
        bool high_ok = up < 0 || (even && !up);
        if (!low_ok && !high_ok) continue;
        int next = digit_at(&exact, i + 1);
        bool round_up = next > 5 || (next == 5 && (prefix & 1));
        if (next == 5 && !round_up) {
            for (int k = i + 2; k < exact.count; ++k) {
                if (digit_at(&exact, k)) {
                    round_up = true;
                    break;
                }
            }
        }
        if (high_ok && (!low_ok || round_up)) ++prefix;
        while (prefix && !(prefix % 10)) {
            prefix /= 10;
            ++e;
        }
        size_t n = decimal(digits, prefix, false);
        *point = (int)n + e;
        return n;
    }
    *point = 1;
    return decimal(digits, 0, false);
}

size_t real_text(char *dest, double value, bool single) {
    size_t n = 0;
    if (value != value) {
        __builtin_memcpy(dest, "nan", 3);
        return 3;
    }
    if (bits_real(value) >> 63) {
        dest[n++] = '-';
        value = -value;
    }
    if (!__builtin_isfinite(value) || !value) {
        __builtin_memcpy(dest + n, value ? "inf" : "0.0", 3);
        return n + 3;
    }
    int point;
    char digits[24];
    int length = (int)shortest(digits, &point, value, single);
    if (point <= -4 || point > 16) {
        dest[n++] = digits[0];
        if (length > 1) dest[n++] = '.';
        for (int i = 1; i < length; ++i) dest[n++] = digits[i];
        dest[n++] = 'e';
        int exponent = point - 1;
        dest[n++] = exponent < 0 ? '-' : '+';
        if (exponent < 0) exponent = -exponent;
        if (exponent < 10) dest[n++] = '0';
        n += decimal(dest + n, (uint64_t)exponent, false);
    } else {
        if (point <= 0) dest[n++] = '0';
        for (int i = 0; i < point; ++i) dest[n++] = i < length ? digits[i] : '0';
        dest[n++] = '.';
        if (point >= length) dest[n++] = '0';
        for (int i = point; i < length; ++i) dest[n++] = i < 0 ? '0' : digits[i];
    }
    return n;
}
