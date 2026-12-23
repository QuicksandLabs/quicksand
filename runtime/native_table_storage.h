#ifndef QS_NATIVE_TABLE_STORAGE_H
#define QS_NATIVE_TABLE_STORAGE_H

#include "native_swiss.h"

static int allocate_native_table(State *s, PackedList *dst, Type type, uint32_t capacity, uint64_t seed) {
    TableStorage layout = native_table_layout(type, capacity);
    if (layout.header || layout.bytes > MAX_HEAP) return failure(s, E_MEMORY);
    Allocation *owner = acquire_unique(s, layout.bytes);
    if (!owner) return failure(s, E_MEMORY);
    Swiss *t = (Swiss *)(void *)owner->data;
    // The former type word is zero padding in the unique representation.
    *t = (Swiss){.seed = seed, .mask = capacity - 1, .used = type & FLAT_TABLE ? capacity : 0,
                 .keys = (uint32_t)layout.keys, .values = (uint32_t)layout.values};
    reset_table_control(t, (type & FLAT_TABLE) != 0);
    release_unique_packed(*dst);
    *dst = (PackedList){owner, 0};
    return OK;
}

static uint32_t native_insert_position(Swiss *t, Type type, uint32_t slot, uint64_t hash) {
    return table_insert_position(t, (type & FLAT_TABLE) != 0, slot, hash);
}

static void move_native_cell(unsigned char *to, unsigned char *from, unsigned width, bool swap) {
    if (swap) {
        unsigned char saved[8];
        __builtin_memcpy(saved, to, width);
        __builtin_memcpy(to, from, width);
        __builtin_memcpy(from, saved, width);
    } else __builtin_memcpy(to, from, width);
}

static void move_native_entry(Swiss *dst, uint32_t i, Swiss *src, uint32_t j, Type type, bool swap) {
    Type key = table_key(type), value = table_item(type);
    move_native_cell(native_table_cell(dst, key, i, false), native_table_cell(src, key, j, false),
                     native_table_width(key), swap);
    if (value)
        move_native_cell(native_table_cell(dst, value, i, true), native_table_cell(src, value, j, true),
                         native_table_width(value), swap);
}

#endif
