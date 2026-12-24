#ifndef QS_NATIVE_SWISS_H
#define QS_NATIVE_SWISS_H

#include "swiss.h"
#include "scalar_cell.h"

/* Unique tables use a packed two-word owner. The table header has no
 * live type field: scalar cells or text header pointers are selected
 * statically, and the compiler chooses the appropriate destructor. */
typedef TableHit (*NativeProbe)(Swiss *, Type, uint64_t, uint64_t);
typedef struct { uint64_t status, bits; } NativeTableResult;
typedef struct { uint64_t cursor, found; } NativeTableStep;

static inline Swiss *native_swiss(const PackedList *table) {
    return (Swiss *)(void *)table->allocation->data;
}

static inline unsigned native_table_width(Type type) {
#if defined(QS_NATIVE_TEXT_KEYS) || defined(QS_NATIVE_TEXT_ITEMS)
    if (string(type)) return sizeof(uint64_t);
#endif
    return element_bytes(type);
}

static inline TableStorage native_table_layout(Type type, uint32_t capacity) {
#ifdef QS_NATIVE_TEXT_KEYS
    return native_text_table_storage(type, capacity);
#elif defined(QS_NATIVE_TEXT_ITEMS)
    return native_text_item_table_storage(type, capacity);
#else
    return table_storage(type, capacity);
#endif
}

static inline unsigned char *native_table_cell(Swiss *t, Type type, uint32_t pos, bool value) {
    return (unsigned char *)t + (value ? t->values : t->keys) + (size_t)pos * native_table_width(type);
}

static inline uint64_t native_table_read(Swiss *t, Type type, uint32_t pos, bool value) {
    Type cell = value ? table_item(type) : table_key(type);
#ifdef QS_NATIVE_TEXT_KEYS
    if (!value) {
        uint64_t pointer;
        __builtin_memcpy(&pointer, native_table_cell(t, cell, pos, false), sizeof(pointer));
        return pointer;
    }
#elif defined(QS_NATIVE_TEXT_ITEMS)
    if (value) {
        uint64_t pointer;
        __builtin_memcpy(&pointer, native_table_cell(t, cell, pos, true), sizeof(pointer));
        return pointer;
    }
#endif
    return scalar_cell_bits(native_table_cell(t, cell, pos, value), cell);
}

static inline void native_table_write(Swiss *t, Type type, uint32_t pos, uint64_t bits, bool value) {
    Type cell = value ? table_item(type) : table_key(type);
#ifdef QS_NATIVE_TEXT_KEYS
    if (!value) {
        __builtin_memcpy(native_table_cell(t, cell, pos, false), &bits, sizeof(bits));
        return;
    }
#elif defined(QS_NATIVE_TEXT_ITEMS)
    if (value) {
        __builtin_memcpy(native_table_cell(t, cell, pos, true), &bits, sizeof(bits));
        return;
    }
#endif
    store_scalar_cell(native_table_cell(t, cell, pos, value), bits, cell);
}

static inline bool native_table_live(Swiss *t, Type type, uint32_t i) {
    if (type & FLAT_TABLE) return t->control[i] < CTRL_EMPTY;
    return !(table_dead(t)[i / 64] & (UINT64_C(1) << (i % 64)));
}

uint64_t native_table_hash(Swiss *t, Type type, uint64_t bits);
TableHit rt_native_probe8(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_probe16(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_probe32(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_probe64(Swiss *, Type, uint64_t, uint64_t);
uint32_t native_table_next(Swiss *, Type, uint32_t);

int rt_new_unique_table(State *, PackedList *, uint64_t, uint64_t, Type, unsigned);
int rt_put_unique_table(State *, PackedList *, uint64_t, uint64_t, Type, NativeProbe);
NativeTableResult rt_get_unique_table(State *, const PackedList *, uint64_t, uint64_t, NativeProbe);
NativeTableResult rt_remove_unique_table(State *, PackedList *, uint64_t, uint64_t, NativeProbe);
#ifndef QS_NATIVE_TEXT_ITEMS
NativeTableStep rt_step_unique_table(const PackedList *, uint64_t, Type);
#endif
NativeTableResult rt_read_unique_table(State *, const PackedList *, uint64_t, uint64_t);
int rt_replace_unique_table(State *, PackedList *, uint64_t, uint64_t, Type);

int rt_update_unique_table(State *, PackedList *, const PackedList *, Type, NativeProbe);
#ifndef QS_NATIVE_TEXT_ITEMS
int rt_combine_unique_table(State *, PackedList *, const PackedList *, const PackedList *, uint64_t, NativeProbe);
#endif
uint64_t rt_equal_unique_table(const PackedList *, const PackedList *, Type, Type, unsigned, NativeProbe);
int rt_clone_unique_table(State *, PackedList *, const PackedList *, Type);

int rt_collect_unique_table(State *, PackedList *, const PackedList *, Type, unsigned);

#endif
