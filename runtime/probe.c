#include "swiss.h"
#include <immintrin.h>

static inline uint64_t fold_product(uint64_t x, uint64_t y) {
    __uint128_t product = (__uint128_t)x * y;
    return (uint64_t)product ^ (uint64_t)(product >> 64);
}

static inline uint64_t mix(uint64_t value, uint64_t seed) {
    return fold_product(value ^ seed ^ UINT64_C(0xa0761d6478bd642f), value + UINT64_C(0xe7037ed1a0b428db));
}

static inline uint64_t text_word(Value key, size_t width, size_t position, size_t count) {
    if (key.stride == (int64_t)width && count == 8) {
        uint64_t word;
        __builtin_memcpy(&word, data(key) + position, 8);
        return word;
    }
    uint64_t result = 0;
    for (size_t i = 0; i < count; ++i) {
        size_t at = position + i;
        const unsigned char *p = data(key) + (int64_t)(at / width) * key.stride;
        result |= (uint64_t)p[at % width] << (8 * i);
    }
    return result;
}

static uint64_t text_hash(Value key, size_t width, uint64_t seed) {
    size_t length = (size_t)key.length * width;
    uint64_t result = mix(length, seed);
    size_t pos = 0;
    while (length - pos >= 16) {
        uint64_t a = text_word(key, width, pos, 8);
        uint64_t b = text_word(key, width, pos + 8, 8);
        result = fold_product(a ^ result, b ^ seed);
        pos += 16;
    }
    size_t tail = length - pos;
    uint64_t a = text_word(key, width, pos, tail < 8 ? tail : 8);
    uint64_t b = tail < 8 ? 0 : text_word(key, width, length - 8, 8);
    return mix(fold_product(a ^ result, b ^ UINT64_C(0x8ebc6af09c88c6e3)), seed);
}

uint64_t table_hash(Swiss *t, Value key) {
    Type type = table_key(t->type);
    if (string(type)) return text_hash(key, text_width(type), t->seed);
    uint64_t bits = floating(type) && !(key.bits << 1) ? 0 : key.bits;
    return mix(bits, t->seed);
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

static inline bool key_matches(Value v, Swiss *t, Value key, uint32_t pos) {
    Type type = table_key(t->type);
    Value column = table_column(v, t->keys, type);
    if (string(type)) {
        Value *candidate = item(column, pos);
        return candidate->length == key.length && !compare_value(type, *candidate, key);
    }
    uint64_t bits = list_value(column, pos, type).bits;
    return floating(type) ? real_bits(bits) == real_bits(key.bits) : bits == key.bits;
}

typedef Group (*Scan)(const unsigned char *, unsigned char);

__attribute__((always_inline))
static inline TableHit lookup(Value v, Value key, uint64_t hash, unsigned width, Scan scan) {
    Swiss *t = swiss(v);
    uint32_t start = (uint32_t)hash & t->mask;
    unsigned char h2 = (unsigned char)(hash >> 57);
    uint32_t first = UINT32_MAX, advance = 0;
    for (;;) {
        Group group = scan(t->control + start, h2);
        while (group.match) {
            uint32_t slot = (start + (unsigned)__builtin_ctzll(group.match)) & t->mask;
            uint32_t position = table_position(t, slot);
            if (key_matches(v, t, key, position)) return (TableHit){slot, position};
            group.match &= group.match - 1;
        }
        if (group.available && first == UINT32_MAX)
            first = (start + (unsigned)__builtin_ctzll(group.available)) & t->mask;
        if (group.empty) return (TableHit){first, UINT32_MAX};
        start = next_group(start, &advance, width, t->mask);
    }
}

TableHit rt_probe8(Value v, Value key, uint64_t hash) {
    return lookup(v, key, hash, 8, group8);
}

TableHit rt_probe16(Value v, Value key, uint64_t hash) {
    return lookup(v, key, hash, 16, group16);
}

__attribute__((target("avx2")))
TableHit rt_probe32(Value v, Value key, uint64_t hash) {
    return lookup(v, key, hash, 32, group32);
}

__attribute__((target("avx512f,avx512bw")))
TableHit rt_probe64(Value v, Value key, uint64_t hash) {
    return lookup(v, key, hash, 64, group64);
}

uint32_t table_vacant(Swiss *t, uint64_t hash) {
    uint32_t start = (uint32_t)hash & t->mask, advance = 0;
    for (;;) {
        uint64_t free = group16(t->control + start, 0).available;
        if (free) return (start + (unsigned)__builtin_ctzll(free)) & t->mask;
        start = next_group(start, &advance, 16, t->mask);
    }
}

uint32_t table_next(Swiss *t, uint32_t start) {
    if (t->type & FLAT_TABLE) {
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
