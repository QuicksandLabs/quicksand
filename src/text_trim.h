#ifndef QS_TEXT_TRIM_H
#define QS_TEXT_TRIM_H

#include "text_span_decode.h"
#include "unicode_space.h"

typedef struct {
    int64_t start, end;
} TrimWindow;

static inline bool trim_byte_space(unsigned c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

static inline TrimWindow trim_default_byte(TextSpan text, unsigned op) {
    int64_t start = 0, end = text.length;
    if (op != RSTRIP) while (start < end && trim_byte_space(span_unit(false, text, start))) ++start;
    if (op != LSTRIP) while (start < end && trim_byte_space(span_unit(false, text, end - 1))) --end;
    return (TrimWindow){start, end};
}

static inline size_t trim_scalar(TextSpan text, int64_t at, Type type, uint32_t *scalar) {
    if (type == UTF16 || type == UTF8) {
        size_t width = span_decode_scalar(text, at, type == UTF16, scalar);
        if (width) return width;
    }
    *scalar = span_unit(type == UTF16, text, at);
    return 1;
}

static inline int64_t trim_scalar_start(TextSpan text, int64_t start, int64_t end, Type type) {
    int64_t last = end - 1;
    if (type == UTF16) {
        if (last > start && unit_kind(span_unit(true, text, last)) == LOW_SURROGATE) --last;
    } else if (type == UTF8) {
        while (last > start && end - last < 4 && (span_unit(false, text, last) & 0xc0) == 0x80) --last;
    }
    return last;
}

static inline __attribute__((always_inline)) bool trim_ascii_space(uint32_t scalar) {
#define ASCII_BITS(first, last) | (((UINT64_C(1) << ((last) - (first) + 1)) - 1) << (first))
    const uint64_t spaces = 0 QS_UNICODE_ASCII_SPACES(ASCII_BITS);
#undef ASCII_BITS
    return scalar <= 32 && ((spaces >> scalar) & 1u);
}

static inline bool trim_unicode_space(uint32_t scalar) {
#define MATCH_SPACE(first, last) if (scalar >= (first) && scalar <= (last)) return true;
    QS_UNICODE_NONASCII_SPACES(MATCH_SPACE)
#undef MATCH_SPACE
    return false;
}

static inline size_t trim_space8(TextSpan text, int64_t at) {
    uint32_t scalar;
    size_t width = span_decode_scalar(text, at, false, &scalar);
    return width && trim_unicode_space(scalar) ? width : 0;
}

static inline bool trim_space16(TextSpan text, int64_t at) {
    unsigned scalar = span_unit(true, text, at);
    return scalar < 0x80 ? trim_ascii_space(scalar) : trim_unicode_space(scalar);
}

static inline TrimWindow trim_default16(TextSpan text, unsigned op) {
    int64_t start = 0, end = text.length;
    if (op != RSTRIP) while (start < end && trim_space16(text, start)) ++start;
    if (op != LSTRIP) while (start < end && trim_space16(text, end - 1)) --end;
    return (TrimWindow){start, end};
}

static inline TrimWindow trim_default8(TextSpan text, unsigned op) {
    int64_t start = 0, end = text.length;
    if (op != RSTRIP) while (start < end) {
        unsigned first = span_unit(false, text, start);
        if (first < 0x80) {
            if (!trim_ascii_space(first)) break;
            ++start;
        } else {
            size_t width = trim_space8(text, start);
            if (!width) break;
            start += (int64_t)width;
        }
    }
    if (op != LSTRIP) while (start < end) {
        unsigned last = span_unit(false, text, end - 1);
        if (last < 0x80) {
            if (!trim_ascii_space(last)) break;
            --end;
        } else {
            int64_t at = trim_scalar_start(text, start, end, UTF8);
            if ((int64_t)trim_space8(text, at) != end - at) break;
            end = at;
        }
    }
    return (TrimWindow){start, end};
}

static inline bool trim_member(TextSpan set, Type type, uint32_t scalar, const uint64_t *bytes, uint64_t mask) {
    if (scalar < 256) return (bytes[scalar / 64] >> (scalar % 64)) & 1u;
    if (!((mask >> (scalar % 64)) & 1u)) return false;
    for (int64_t at = 0; at < set.length;) {
        uint32_t member;
        size_t width = trim_scalar(set, at, type, &member);
        if (member == scalar) return true;
        at += (int64_t)width;
    }
    return false;
}

static inline TrimWindow trim_set(TextSpan text, TextSpan set, Type type, unsigned op) {
    uint64_t bytes[4] = {0}, mask = 0;
    int64_t start = 0, end = text.length;
    if (end && set.length) {
        for (int64_t at = 0; at < set.length;) {
            uint32_t scalar;
            at += (int64_t)trim_scalar(set, at, type, &scalar);
            uint64_t flag = UINT64_C(1) << (scalar % 64);
            if (scalar < 256) bytes[scalar / 64] |= flag;
            else mask |= flag;
        }
        if (op != RSTRIP) while (start < end) {
            uint32_t scalar;
            size_t width = trim_scalar(text, start, type, &scalar);
            if (!trim_member(set, type, scalar, bytes, mask)) break;
            start += (int64_t)width;
        }
        if (op != LSTRIP) while (start < end) {
            uint32_t scalar;
            int64_t at = trim_scalar_start(text, start, end, type);
            if ((int64_t)trim_scalar(text, at, type, &scalar) != end - at ||
                !trim_member(set, type, scalar, bytes, mask)) break;
            end = at;
        }
    }
    return (TrimWindow){start, end};
}

#endif
