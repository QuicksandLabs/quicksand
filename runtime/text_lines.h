#ifndef QS_TEXT_LINES_H
#define QS_TEXT_LINES_H

#include <emmintrin.h>

typedef unsigned (*LineBreak)(TextSpan text, int64_t *at);

static unsigned byte_line(TextSpan text, int64_t *at) {
    int64_t i = *at;
    if (text.stride == 1) {
        __m128i newline = _mm_set1_epi8('\n'), carriage = _mm_set1_epi8('\r');
        for (; text.length - i >= 16; i += 16) {
            __m128i chunk = _mm_loadu_si128((const __m128i_u *)(const void *)(text.base + i));
            __m128i hits = _mm_or_si128(_mm_cmpeq_epi8(chunk, newline), _mm_cmpeq_epi8(chunk, carriage));
            unsigned mask = (unsigned)_mm_movemask_epi8(hits);
            if (mask) {
                *at = i + __builtin_ctz(mask);
                return 1;
            }
        }
    }
    for (int64_t offset = i * text.stride; i < text.length; ++i, offset += text.stride) {
        unsigned byte = text.base[offset];
        if (byte == '\r' || byte == '\n') break;
    }
    *at = i;
    return i < text.length;
}

static inline bool ascii_line_break(unsigned c) {
    return (c - 0x0a <= 3) || (c - 0x1c <= 2);
}

static int64_t ordinary_ascii_prefix(TextSpan text, int64_t at, bool wide) {
    unsigned width = wide ? 2 : 1;
    int64_t lanes = 16 / width;
    if (text.stride != width) return at;
    __m128i floor = wide ? _mm_set1_epi16(31) : _mm_set1_epi8(31);
    __m128i ceiling = _mm_set1_epi16(128);
    for (; text.length - at >= lanes; at += lanes) {
        const unsigned char *start = text.base + at * width;
        __m128i chunk = _mm_loadu_si128((const __m128i_u *)(const void *)start);
        __m128i plain = wide ? _mm_and_si128(_mm_cmpgt_epi16(chunk, floor), _mm_cmpgt_epi16(ceiling, chunk)) :
                             _mm_cmpgt_epi8(chunk, floor);
        if (_mm_movemask_epi8(plain) != 0xffff) break;
    }
    return at;
}

static unsigned utf8_line(TextSpan text, int64_t *at) {
    int64_t i = ordinary_ascii_prefix(text, *at, false), offset = i * text.stride;
    unsigned width = 0;
    for (; i < text.length; ++i, offset += text.stride) {
        unsigned byte = text.base[offset];
        if (byte < 0x20) {
            if (ascii_line_break(byte)) width = 1;
        } else if (byte == 0xc2 && text.length - i >= 2 && text.base[offset + text.stride] == 0x85) {
            width = 2;
        } else if (byte == 0xe2 && text.length - i >= 3 && text.base[offset + text.stride] == 0x80 &&
                   (unsigned)text.base[offset + 2 * text.stride] - 0xa8 <= 1) {
            width = 3;
        }
        if (width) break;
    }
    *at = i;
    return width;
}

static unsigned utf16_line(TextSpan text, int64_t *at) {
    int64_t i = ordinary_ascii_prefix(text, *at, true), offset = i * text.stride;
    for (; i < text.length; ++i, offset += text.stride) {
        unsigned code = read_unit16(text.base + offset);
        if (code < 0x80 ? ascii_line_break(code) : code == 0x85 || code - 0x2028 <= 1) break;
    }
    *at = i;
    return i < text.length;
}

#endif
