#include "native_swiss.h"
#include "swiss_groups.h"

uint64_t native_table_hash(Swiss *t, Type type, uint64_t bits) {
    if (floating(table_key(type)) && !(bits << 1)) bits = 0;
    return mix(bits, t->seed);
}

typedef Group (*Scan)(const unsigned char *, unsigned char);

__attribute__((always_inline))
static inline TableHit native_lookup(Swiss *t, Type type, uint64_t key, uint64_t hash,
                                     unsigned width, Scan scan) {
    uint32_t start = (uint32_t)hash & t->mask;
    unsigned char h2 = (unsigned char)(hash >> 57);
    uint32_t first = UINT32_MAX, advance = 0;
    bool flat = (type & FLAT_TABLE) != 0;
    bool real = floating(table_key(type));
    for (;;) {
        Group group = scan(t->control + start, h2);
        while (group.match) {
            uint32_t slot = (start + (unsigned)__builtin_ctzll(group.match)) & t->mask;
            uint32_t position = flat ? slot : table_index(t)[slot];
            uint64_t cell = native_table_read(t, type, position, false);
            if (real ? real_bits(cell) == real_bits(key) : cell == key)
                return (TableHit){slot, position};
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

uint32_t native_table_next(Swiss *t, Type type, uint32_t start) {
    return table_next_entry(t, (type & FLAT_TABLE) != 0, start);
}
