#ifndef QS_TEXT_SPAN_DECODE_H
#define QS_TEXT_SPAN_DECODE_H

#include "search.h"

static inline size_t span_decode_scalar(TextSpan source, int64_t at, bool wide, uint32_t *scalar) {
    size_t left = (size_t)(source.length - at);
    return wide ? decode_utf16(source.base + at * 2,left,scalar) :
                  decode_utf8(source.base + at,left,scalar);
}

#endif
