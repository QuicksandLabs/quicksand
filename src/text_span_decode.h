#ifndef QS_TEXT_SPAN_DECODE_H
#define QS_TEXT_SPAN_DECODE_H

#include "search.h"

static inline size_t span_decode_scalar(TextSpan source, int64_t at, bool wide, uint32_t *scalar) {
    size_t left = (size_t)(source.length - at);
    unsigned char bytes[4];
    if (wide) {
        const unsigned char *start = source.base + at * source.stride;
        if (source.stride == 2) return decode_utf16(start, left, scalar);
        store_unit16(bytes, read_unit16(start));
        if (left > 1) store_unit16(bytes + 2, read_unit16(start + source.stride));
        return decode_utf16(bytes, left, scalar);
    }
    if (source.stride == 1) return decode_utf8(source.base + at, left, scalar);
    size_t count = left > 4 ? 4 : left;
    for (size_t i = 0; i < count; ++i) bytes[i] = source.base[(at + (int64_t)i) * source.stride];
    return decode_utf8(bytes, count, scalar);
}

#endif
