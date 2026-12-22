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


#endif
