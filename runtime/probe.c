#include "swiss.h"
#include "swiss_groups.h"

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
    return table_next_entry(t, (t->type & FLAT_TABLE) != 0, start);
}
