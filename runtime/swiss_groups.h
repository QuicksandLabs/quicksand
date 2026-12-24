#ifndef QS_SWISS_GROUPS_H
#define QS_SWISS_GROUPS_H

#include "swiss.h"
#include <immintrin.h>

static inline uint64_t fold_product(uint64_t x, uint64_t y) {
    __uint128_t product = (__uint128_t)x * y;
    return (uint64_t)product ^ (uint64_t)(product >> 64);
}

static inline uint64_t mix(uint64_t value, uint64_t seed) {
    return fold_product(value ^ seed ^ UINT64_C(0xa0761d6478bd642f), value + UINT64_C(0xe7037ed1a0b428db));
}

typedef struct {
    uint64_t match, empty, available;
} Group;

static inline uint64_t high_bits(uint64_t word) {
    return (((word >> 7) & UINT64_C(0x0101010101010101)) * UINT64_C(0x0102040810204080)) >> 56;
}

static inline uint64_t match_byte(uint64_t word, unsigned char byte) {
    const uint64_t low = UINT64_C(0x7f7f7f7f7f7f7f7f);
    uint64_t x = word ^ (UINT64_C(0x0101010101010101) * byte);
    return high_bits(~(((x & low) + low) | x));
}

static inline Group group8(const unsigned char *p, unsigned char h2) {
    uint64_t word;
    __builtin_memcpy(&word, p, sizeof(word));
    return (Group){match_byte(word, h2), match_byte(word, CTRL_EMPTY), high_bits(word)};
}

static inline Group group16(const unsigned char *p, unsigned char h2) {
    __m128i ctrl = _mm_loadu_si128((const __m128i *)(const void *)p);
    __m128i match = _mm_cmpeq_epi8(ctrl, _mm_set1_epi8((char)h2));
    __m128i empty = _mm_cmpeq_epi8(ctrl, _mm_set1_epi8((char)CTRL_EMPTY));
    return (Group){(unsigned)_mm_movemask_epi8(match), (unsigned)_mm_movemask_epi8(empty),
                   (unsigned)_mm_movemask_epi8(ctrl)};
}

__attribute__((target("avx2")))
static inline Group group32(const unsigned char *p, unsigned char h2) {
    __m256i ctrl = _mm256_loadu_si256((const __m256i *)(const void *)p);
    __m256i match = _mm256_cmpeq_epi8(ctrl, _mm256_set1_epi8((char)h2));
    __m256i empty = _mm256_cmpeq_epi8(ctrl, _mm256_set1_epi8((char)CTRL_EMPTY));
    return (Group){(unsigned)_mm256_movemask_epi8(match), (unsigned)_mm256_movemask_epi8(empty),
                   (unsigned)_mm256_movemask_epi8(ctrl)};
}

__attribute__((target("avx512f,avx512bw")))
static inline Group group64(const unsigned char *p, unsigned char h2) {
    __m512i ctrl = _mm512_loadu_si512((const void *)p);
    uint64_t match = _mm512_cmpeq_epi8_mask(ctrl, _mm512_set1_epi8((char)h2));
    uint64_t empty = _mm512_cmpeq_epi8_mask(ctrl, _mm512_set1_epi8((char)CTRL_EMPTY));
    return (Group){match, empty, _mm512_movepi8_mask(ctrl)};
}

static inline uint32_t next_group(uint32_t offset, uint32_t *advance, uint32_t width, uint32_t mask) {
    uint32_t block = *advance & ~(CTRL_BLOCK - 1u);
    *advance += width;
    if (*advance % CTRL_BLOCK == 0) offset += block;
    return (offset + width) & mask;
}

static inline uint32_t table_next_entry(Swiss *t, bool flat, uint32_t start) {
    if (flat) {
        while (start < t->used) {
            uint64_t live = ~group16(t->control + start, 0).available & 65535;
            if (live) {
                uint32_t found = start + (unsigned)__builtin_ctzll(live);
                return found < t->used ? found : t->used;
            }
            start += 16;
        }
    } else {
        while (start < t->used) {
            uint64_t live = ~table_dead(t)[start / 64] & (UINT64_MAX << (start % 64));
            if (live) {
                uint32_t found = (start & ~63u) + (unsigned)__builtin_ctzll(live);
                return found < t->used ? found : t->used;
            }
            start = (start & ~63u) + 64;
        }
    }
    return t->used;
}

#endif
