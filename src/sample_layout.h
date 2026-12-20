#ifndef QS_SAMPLE_LAYOUT_H
#define QS_SAMPLE_LAYOUT_H

#include "types.h"

enum {
    SAMPLE_FIELDS = 8,
    SAMPLE_SITES = 65535,
    SAMPLE_RECORDS = 131072,
    SAMPLE_PROBES = 32
};

enum { SAMPLE_GLOBAL, SAMPLE_GROUP, SAMPLE_FREQUENCY, SAMPLE_GROUP_FREQUENCY, SAMPLE_ROLES };

typedef enum { UNORDERED_SAMPLE, UNSIGNED_SAMPLE, SIGNED_SAMPLE, REAL_SAMPLE } SampleOrder;

typedef struct {
    uint64_t hits, finite, inverted, maximum, nan, positive, negative;
} SampleStats;

typedef struct {
    uint64_t id;
    uint64_t values[SAMPLE_FIELDS];
    SampleStats stats;
} SamplePacket;

typedef struct {
    uint64_t id, value, hits;
} SampleCategory;

_Static_assert(sizeof(SamplePacket) == 16 * sizeof(uint64_t), "sample packet size");
_Static_assert(sizeof(SampleCategory) == 3 * sizeof(uint64_t), "finite observation size");

static inline uint64_t sample_key(SampleOrder order, uint64_t bits) {
    uint64_t sign = UINT64_C(1) << 63;
    if (order == REAL_SAMPLE && (bits & sign)) return ~bits;
    return order == REAL_SAMPLE || order == SIGNED_SAMPLE ? bits ^ sign : bits;
}

static inline uint64_t sample_bits(SampleOrder order, uint64_t key) {
    uint64_t sign = UINT64_C(1) << 63;
    if (order == REAL_SAMPLE && !(key & sign)) return ~key;
    return order == REAL_SAMPLE || order == SIGNED_SAMPLE ? key ^ sign : key;
}

static inline uint64_t sample_id(unsigned ordinal, unsigned role) {
    return (uint64_t)ordinal + 1 + ((uint64_t)role << 16);
}

static inline unsigned sample_capacity(unsigned sites) {
    unsigned n = 1024;
    while (n < sites * 32 && n < 32768) n *= 2;
    return n;
}

static inline unsigned sample_space(unsigned sites, unsigned categories) {
    return sites ? 1 + SAMPLE_ROLES + (sites + sample_capacity(sites)) * 16 + categories * 3 : 0;
}

static inline uint64_t sample_layout(unsigned offset, unsigned sites) {
    return sites ? offset | ((uint64_t)sites << 32) | ((uint64_t)(sample_capacity(sites) - 1) << 48) : 0;
}

int record_samples(uint64_t *base, uint64_t layout, int fd);

#endif
