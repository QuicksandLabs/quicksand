#ifndef QS_TEXT_EDIT_H
#define QS_TEXT_EDIT_H

#include "unicode.h"

static inline bool utf8_edit_span(const unsigned char *data, int64_t length, int64_t stride,
                                  int64_t pos, unsigned char byte) {
    if (data[pos * stride] < 128) return byte < 128;
    int64_t start = pos;
    while (start > 0 && pos - start < 3 && (data[start * stride] & 192) == 128) --start;
    unsigned char scalar[4];
    size_t n = (size_t)(length - start);
    if (n > sizeof(scalar)) n = sizeof(scalar);
    size_t index = (size_t)(pos - start);
    if (index >= n) return false;
    for (size_t i = 0; i < n; ++i) scalar[i] = data[(start + (int64_t)i) * stride];
    size_t original = scalar_width(scalar, n);
    scalar[index] = byte;
    return index < original && scalar_width(scalar, n) == original;
}

static inline bool utf16_edit_unit(uint16_t existing, uint16_t next) {
    return unit_kind(existing) == unit_kind(next);
}

#endif
