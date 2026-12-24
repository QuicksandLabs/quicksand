#ifndef QS_TYPE_RELATION_SPARSE_H
#define QS_TYPE_RELATION_SPARSE_H

#include <stddef.h>
#include <stdint.h>

/* Sparse high-term edges complement the small per-row bitset. Zero is
 * the empty sentinel; a key always contains a nonzero upper term ID. */
static inline uint64_t type_relation_key(unsigned lower, unsigned upper) {
    return ((uint64_t)lower << 32) | upper;
}

static inline size_t type_relation_sparse_slot(const uint64_t *keys, size_t capacity, uint64_t key) {
    uint64_t hash = key ^ (key >> 33);
    hash ^= (hash & (UINT64_MAX >> 11)) << 11;
    hash ^= hash >> 7;
    hash ^= (hash & (UINT64_MAX >> 9)) << 9;
    hash ^= hash >> 32;
    size_t at = (size_t)hash & (capacity - 1);
    for (size_t n = 0; n < capacity; ++n) {
        if (!keys[at] || keys[at] == key) return at;
        at = (at + 1) & (capacity - 1);
    }
    return capacity; // full table: caller must diagnose, never lose an edge
}

#endif
