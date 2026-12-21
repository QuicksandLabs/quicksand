#ifndef QS_DECIMAL_INTEGER_H
#define QS_DECIMAL_INTEGER_H

#include "types.h"

static inline bool decimal_digit(uint64_t *value, uint64_t limit, unsigned byte) {
    unsigned digit = byte - '0';
    if (digit > 9 || digit > limit || *value > (limit - digit) / 10) return false;
    *value = *value * 10 + digit;
    return true;
}

static inline bool parse_decimal_integer(const unsigned char *data, int64_t length, int64_t stride,
                                         Type type, uint64_t *bits) {
    if (length <= 0) return false;
    unsigned char first = data[0];
    bool minus = first == '-';
    int64_t i = minus || first == '+';
    if (i == length || (minus && unsigned_type(type))) return false;
    uint64_t limit = minus ? negative_limit(type) : maximum(type), value = 0;
    for (; i < length; ++i)
        if (!decimal_digit(&value, limit, data[i * stride])) return false;
    *bits = minus ? -value : value;
    return true;
}

#endif
