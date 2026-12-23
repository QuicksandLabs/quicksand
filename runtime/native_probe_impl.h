#include "native_swiss.h"
#include "swiss_groups.h"

uint64_t native_table_hash(Swiss *t, Type type, uint64_t bits) {
#ifdef QS_NATIVE_TEXT_KEYS
    const unsigned char *header = (const unsigned char *)(uintptr_t)bits;
#ifdef QS_NATIVE_NULLABLE_TEXT_KEYS
    const unsigned char *bytes = header ? header + TEXT_PREFIX : NULL;
#else
    const unsigned char *bytes = header + TEXT_PREFIX;
#endif
    size_t length = whole_text_length(header) * text_width(table_key(type));
    uint64_t result = mix(length, t->seed);
    size_t pos = 0;
    while (length - pos >= 16) {
        uint64_t a, b;
        __builtin_memcpy(&a, bytes + pos, 8);
        __builtin_memcpy(&b, bytes + pos + 8, 8);
        result = fold_product(a ^ result, b ^ t->seed);
        pos += 16;
    }
    uint64_t a = 0, b = 0;
    size_t tail = length - pos;
    for (size_t i = 0; i < (tail < 8 ? tail : 8); ++i) a |= (uint64_t)bytes[pos + i] << (8 * i);
    if (tail >= 8) __builtin_memcpy(&b, bytes + length - 8, 8);
    return mix(fold_product(a ^ result, b ^ UINT64_C(0x8ebc6af09c88c6e3)), t->seed);
#else
    if (floating(table_key(type)) && !(bits << 1)) bits = 0;
    return mix(bits, t->seed);
#endif
}

typedef Group (*Scan)(const unsigned char *, unsigned char);

__attribute__((always_inline))
static inline TableHit native_lookup(Swiss *t, Type type, uint64_t key, uint64_t hash,
                                     unsigned width, Scan scan) {
    uint32_t start = (uint32_t)hash & t->mask;
    unsigned char h2 = (unsigned char)(hash >> 57);
    uint32_t first = UINT32_MAX, advance = 0;
    bool flat = (type & FLAT_TABLE) != 0;
#ifndef QS_NATIVE_TEXT_KEYS
    bool real = floating(table_key(type));
#endif
    for (;;) {
        Group group = scan(t->control + start, h2);
        while (group.match) {
            uint32_t slot = (start + (unsigned)__builtin_ctzll(group.match)) & t->mask;
            uint32_t position = flat ? slot : table_index(t)[slot];
            uint64_t cell = native_table_read(t, type, position, false);
#ifdef QS_NATIVE_TEXT_KEYS
            const unsigned char *a = (const unsigned char *)(uintptr_t)cell;
            const unsigned char *b = (const unsigned char *)(uintptr_t)key;
            size_t length = whole_text_length(a);
#ifdef QS_NATIVE_NULLABLE_TEXT_KEYS
            if (a == b || (length == whole_text_length(b) &&
                (!length || !compare_bytes(a + TEXT_PREFIX, b + TEXT_PREFIX, length * text_width(table_key(type))))))
#else
            if (a == b || (length == whole_text_length(b) &&
                !compare_bytes(a + TEXT_PREFIX, b + TEXT_PREFIX, length * text_width(table_key(type)))))
#endif
                return (TableHit){slot, position};
#else
            if (real ? real_bits(cell) == real_bits(key) : cell == key)
                return (TableHit){slot, position};
#endif
            group.match &= group.match - 1;
        }
        if (group.available && first == UINT32_MAX)
            first = (start + (unsigned)__builtin_ctzll(group.available)) & t->mask;
        if (group.empty) return (TableHit){first, UINT32_MAX};
        start = next_group(start, &advance, width, t->mask);
    }
}

TableHit rt_native_probe8(Swiss *t, Type type, uint64_t key, uint64_t hash) {
    return native_lookup(t, type, key, hash, 8, group8);
}
TableHit rt_native_probe16(Swiss *t, Type type, uint64_t key, uint64_t hash) {
    return native_lookup(t, type, key, hash, 16, group16);
}
__attribute__((target("avx2")))
TableHit rt_native_probe32(Swiss *t, Type type, uint64_t key, uint64_t hash) {
    return native_lookup(t, type, key, hash, 32, group32);
}
__attribute__((target("avx512f,avx512bw")))
TableHit rt_native_probe64(Swiss *t, Type type, uint64_t key, uint64_t hash) {
    return native_lookup(t, type, key, hash, 64, group64);
}

#ifndef QS_NATIVE_TEXT_KEYS
uint32_t native_table_next(Swiss *t, Type type, uint32_t start) {
    return table_next_entry(t, (type & FLAT_TABLE) != 0, start);
}
#endif
