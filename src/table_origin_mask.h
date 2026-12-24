#ifndef QS_TABLE_ORIGIN_MASK_H
#define QS_TABLE_ORIGIN_MASK_H
#include <stdbool.h>
#include <stdint.h>

/* A bit is a requirement that the corresponding caller owner remains
 * live. Union represents alternative result provenance conservatively. */
static inline uint64_t table_origin_bit(unsigned parameter) {
    return parameter < 64 ? UINT64_C(1) << parameter : 0;
}

static inline uint64_t table_origin_join(uint64_t a, uint64_t b) {
    return a | b;
}

static inline bool table_origin_has(uint64_t mask, unsigned parameter) {
    return (mask & table_origin_bit(parameter)) != 0;
}

#endif
