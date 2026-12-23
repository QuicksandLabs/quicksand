#ifndef QS_TABLE_LAYOUT_H
#define QS_TABLE_LAYOUT_H

#include "types.h"
#include "heap_layout.h"

enum { CTRL_EMPTY = 0x80, CTRL_DELETED = 0xfe, CTRL_BLOCK = 64, TABLE_MINIMUM = 8 };

typedef struct {
    uint64_t seed;
    uint32_t mask, deleted, used;
    Type type;
    uint32_t keys, values;
    unsigned char control[];
} Swiss;

typedef struct {
    size_t header, keys, values, bytes;
} TableStorage;

static inline uint32_t table_limit(uint32_t capacity) {
    return capacity - capacity / 8;
}

static inline uint32_t table_capacity(size_t reserve) {
    if (reserve > MAX_HEAP) return 0;
    uint32_t capacity = TABLE_MINIMUM;
    while (table_limit(capacity) < reserve) capacity *= 2;
    return capacity;
}

static inline size_t dead_bytes(uint32_t capacity) {
    return ((capacity + 63) / 64) * sizeof(uint64_t);
}

static inline size_t table_column_space(Type type, size_t capacity, size_t *managed, size_t *other) {
    size_t *offset = sequence(type) ? managed : other;
    size_t result = *offset;
    if (type) *offset += capacity * element_bytes(type);
    return result;
}

static inline TableStorage table_storage(Type type, uint32_t capacity) {
    Type key = table_key(type), value = table_item(type);
    bool flat = (type & FLAT_TABLE) != 0;
    size_t managed = sequence(key) || sequence(value) ? MANAGED_PREFIX : 0;
    size_t header = managed + (size_t)(sequence(key) + sequence(value)) * capacity * SLOT_SIZE;
    size_t other = header + sizeof(Swiss) + capacity + CTRL_BLOCK;
    if (!flat) other += capacity * sizeof(uint32_t) + dead_bytes(capacity);
    size_t keys = table_column_space(key, capacity, &managed, &other);
    size_t values = table_column_space(value, capacity, &managed, &other);
    return (TableStorage){header, keys, values, other};
}


/* Text-key tables store a native header pointer per key. The compiler
 * chooses static or unique ownership for the whole table. No managed
 * prefix, runtime type word or per-entry ownership flag is needed. */
static inline TableStorage native_text_table_storage(Type type, uint32_t capacity) {
    size_t keys = sizeof(Swiss) + capacity + CTRL_BLOCK;
    if (!(type & FLAT_TABLE)) keys += capacity * sizeof(uint32_t) + dead_bytes(capacity);
    size_t values = keys + capacity * sizeof(uint64_t);
    Type item = table_item(type);
    return (TableStorage){0, keys, values, values + (item ? (size_t)capacity * element_bytes(item) : 0)};
}

/* The scalar key and immutable header-pointer item columns have their
 * native cell widths. Neither an item descriptor nor a managed prefix
 * exists in this representation. */
static inline TableStorage native_text_item_table_storage(Type type, uint32_t capacity) {
    size_t keys = sizeof(Swiss) + capacity + CTRL_BLOCK;
    if (!(type & FLAT_TABLE)) keys += capacity * sizeof(uint32_t) + dead_bytes(capacity);
    size_t values = keys + (size_t)capacity * element_bytes(table_key(type));
    return (TableStorage){0, keys, values, values + (size_t)capacity * sizeof(uint64_t)};
}

#endif
