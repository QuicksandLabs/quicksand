#ifndef QS_UNICODE_H
#define QS_UNICODE_H

#include "types.h"

static inline size_t encode_utf8(unsigned char *out, uint32_t u) {
    size_t n = u < 128 ? 1 : u < 2048 ? 2 : u < 65536 ? 3 : 4;
    if (!out) return n;
    for (size_t i = n - 1; i > 0; --i) {
        out[i] = 128 | (u & 63);
        u >>= 6;
    }
    out[0] = (n == 1 ? 0 : n == 2 ? 192 : n == 3 ? 224 : 240) | u;
    return n;
}

static inline size_t decode_utf8(const unsigned char *p, size_t left, uint32_t *out) {
    size_t n = scalar_width(p, left);
    if (!n) return 0;
    uint32_t u = n == 1 ? *p : *p & (127u >> n);
    for (size_t i = 1; i < n; ++i) u = (u << 6) | (p[i] & 63);
    *out = u;
    return n;
}

static inline uint16_t read_unit16(const void *p) {
    uint16_t word;
    __builtin_memcpy(&word, p, sizeof(word));
    return word;
}

static inline void store_unit16(void *p, uint16_t word) {
    __builtin_memcpy(p, &word, sizeof(word));
}

enum { SINGLE_UNIT, HIGH_SURROGATE, LOW_SURROGATE };

static inline unsigned unit_kind(uint16_t word) {
    if (word < 0xd800 || word > 0xdfff) return SINGLE_UNIT;
    return word < 0xdc00 ? HIGH_SURROGATE : LOW_SURROGATE;
}

static inline size_t encode_utf16(unsigned char *out, uint32_t u) {
    if (u < 65536) {
        if (out) store_unit16(out, (uint16_t)u);
        return 1;
    }
    if (out) {
        u -= 65536;
        store_unit16(out, (uint16_t)(0xd800 + (u >> 10)));
        store_unit16(out + 2, (uint16_t)(0xdc00 + (u & 1023)));
    }
    return 2;
}

static inline size_t decode_utf16(const unsigned char *p, size_t left, uint32_t *out) {
    if (!left) return 0;
    uint16_t word = read_unit16(p);
    if (unit_kind(word) == SINGLE_UNIT) {
        *out = word;
        return 1;
    }
    if (left == 1 || unit_kind(word) != HIGH_SURROGATE) return 0;
    uint16_t next = read_unit16(p + 2);
    if (unit_kind(next) != LOW_SURROGATE) return 0;
    *out = 65536 + ((word - 0xd800u) << 10) + (next - 0xdc00u);
    return 2;
}

static inline size_t to_utf16(unsigned char *out, const unsigned char *p, size_t length, int64_t stride) {
    size_t units = 0;
    for (size_t offset = 0; offset < length;) {
        uint32_t scalar;
        size_t left = length - offset;
        const unsigned char *at = p + (int64_t)offset * stride;
        unsigned char bytes[4];
        if (stride != 1) {
            if (left > sizeof(bytes)) left = sizeof(bytes);
            for (size_t j = 0; j < left; ++j) bytes[j] = at[(int64_t)j * stride];
            at = bytes;
        }
        size_t n = decode_utf8(at, left, &scalar);
        if (!n) return SIZE_MAX;
        offset += n;
        units += encode_utf16(out ? out + units * 2 : NULL, scalar);
    }
    return units;
}

static inline size_t from_utf16(unsigned char *out, const unsigned char *p, size_t length, bool ascii) {
    size_t bytes = 0;
    for (size_t offset = 0; offset < length;) {
        uint32_t scalar;
        size_t n = decode_utf16(p + offset * 2, length - offset, &scalar);
        if (!n || (ascii && scalar >= 128)) return SIZE_MAX;
        offset += n;
        bytes += encode_utf8(out ? out + bytes : NULL, scalar);
    }
    return bytes;
}

#endif
