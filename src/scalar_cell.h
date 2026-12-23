#ifndef QS_SCALAR_CELL_H
#define QS_SCALAR_CELL_H

#include "numeric.h"

static inline uint64_t scalar_cell_bits(const unsigned char *p, Type type) {
    switch (unqualified(type) & ~WRAP) {
    case BOOL: case U8: return *p;
    case I8: return (uint64_t)(int8_t)*p;
    case I16: {
        int16_t n;
        __builtin_memcpy(&n, p, sizeof(n));
        return (uint64_t)n;
    }
    case U16: {
        uint16_t n;
        __builtin_memcpy(&n, p, sizeof(n));
        return n;
    }
    case I32: {
        int32_t n;
        __builtin_memcpy(&n, p, sizeof(n));
        return (uint64_t)n;
    }
    case U32: {
        uint32_t n;
        __builtin_memcpy(&n, p, sizeof(n));
        return n;
    }
    case I64: case U64: case F64: {
        uint64_t n;
        __builtin_memcpy(&n, p, sizeof(n));
        return n;
    }
    case F32: {
        float n;
        __builtin_memcpy(&n, p, sizeof(n));
        return bits_real(n);
    }
    default: __builtin_unreachable();
    }
}


static inline void store_scalar_cell(unsigned char *p, uint64_t bits, Type type) {
    switch (unqualified(type) & ~WRAP) {
    case BOOL: case I8: case U8: *p = (unsigned char)bits; break;
    case I16: case U16: __builtin_memcpy(p, &bits, 2); break;
    case I32: case U32: __builtin_memcpy(p, &bits, 4); break;
    case I64: case U64: case F64: __builtin_memcpy(p, &bits, 8); break;
    case F32: {
        float n = (float)real_bits(bits);
        __builtin_memcpy(p, &n, sizeof(n));
        break;
    }
    }
}

static inline __attribute__((always_inline)) int64_t scalar_index(const unsigned char *p, size_t length,
                                                           uint64_t needle, int32_t stride, Type item) {
    for (size_t i = 0; i < length; ++i)
        if (!compare_numbers(item, scalar_cell_bits(p + (int64_t)i * stride, item), needle)) return (int64_t)i;
    return -1;
}

static inline __attribute__((always_inline)) uint64_t scalar_count(const unsigned char *p, size_t length,
                                                             uint64_t needle, int32_t stride, Type item) {
    uint64_t count = 0;
    for (size_t i = 0; i < length; ++i)
        count += !compare_numbers(item, scalar_cell_bits(p + (int64_t)i * stride, item), needle);
    return count;
}

static inline __attribute__((always_inline)) uint64_t scalar_extreme(const unsigned char *p, size_t length,
                                                               int32_t stride, Type item, bool maximum) {
    int order = maximum ? -1 : 1;
    uint64_t result = scalar_cell_bits(p, item);
    for (size_t i = 1; i < length; ++i) {
        uint64_t next = scalar_cell_bits(p + (int64_t)i * stride, item);
        if (compare_numbers(item, result, next) == order) result = next;
    }
    return result;
}

static inline bool scalar_mutation_index(uint32_t length, uint64_t bits, bool relative,
                                         bool insertion, uint32_t *out) {
    int64_t position = signed_bits(bits);
    if (relative) {
        if (position < -(int64_t)length || position > 0) return false;
        position += length;
    }
    if (position < 0 || (uint64_t)position > length || (!insertion && (uint64_t)position == length)) return false;
    *out = (uint32_t)position;
    return true;
}

static inline __attribute__((always_inline)) int scalar_span_order(const unsigned char *a, size_t na, int32_t sa,
                                                        const unsigned char *b, size_t nb, int32_t sb, Type item) {
    size_t length = na < nb ? na : nb;
    for (size_t i = 0; i < length; ++i) {
        int order = compare_numbers(item, scalar_cell_bits(a + (int64_t)i * sa, item),
                                     scalar_cell_bits(b + (int64_t)i * sb, item));
        if (order) return order;
    }
    return (na > nb) - (na < nb);
}

#endif
