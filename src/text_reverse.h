#ifndef QS_TEXT_REVERSE_H
#define QS_TEXT_REVERSE_H

#include "unicode.h"

static inline void reverse_text_bytes(unsigned char *out, const unsigned char *data, size_t length) {
    for (size_t i = 0; i < length; ++i) out[length - i - 1] = data[i];
}

static inline void reverse_text8(unsigned char *out, const unsigned char *data, size_t length) {
    size_t from = 0, to = length;
    while (from < length) {
        size_t count = scalar_width(data + from, length - from);
        if (!count) count = 1;
        to -= count;
        for (size_t i = 0; i < count; ++i) out[to + i] = data[from + i];
        from += count;
    }
}

static inline void reverse_text16(unsigned char *out, const unsigned char *data, size_t length) {
    size_t from = 0, to = length;
    while (from < length) {
        size_t count = 1;
        if (unit_kind(read_unit16(data + from * 2)) == HIGH_SURROGATE && length - from > 1 &&
            unit_kind(read_unit16(data + (from + 1) * 2)) == LOW_SURROGATE) count = 2;
        to -= count;
        for (size_t i = 0; i < count; ++i) store_unit16(out + (to + i) * 2, read_unit16(data + (from + i) * 2));
        from += count;
    }
}

static inline void reverse_text(unsigned char *out, const unsigned char *data, size_t length, Type type) {
    if (unqualified(type) == UTF8) reverse_text8(out, data, length);
    else if (wide_string(type)) reverse_text16(out, data, length);
    else reverse_text_bytes(out, data, length);
}

#endif
