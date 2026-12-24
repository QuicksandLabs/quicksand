#define QS_INLINE_HEAP_QUERY
#include "native_swiss.h"
#include "table_seed.h"

#include "native_table_storage.h"

int rt_new_unique_table(State *s, PackedList *dst, uint64_t key, uint64_t value, Type type, unsigned reserve) {
    uint32_t capacity = table_capacity(reserve);
    if (!capacity) return failure(s, E_MEMORY);
    uint64_t seed = 0;
    if (next_seed(s, &seed)) return ERROR;
    if (allocate_native_table(s, dst, type, capacity, seed)) return ERROR;
    Swiss *t = native_swiss(dst);
    uint64_t hash = native_table_hash(t, type, key);
    uint32_t pos = native_insert_position(t, type, (uint32_t)hash & t->mask, hash);
    native_table_write(t, type, pos, key, false);
    if (table_item(type)) native_table_write(t, type, pos, value, true);
    dst->length = 1;
    return OK;
}

#include "native_table_mutations.h"

int rt_put_unique_table(State *s, PackedList *v, uint64_t key, uint64_t value, Type type, NativeProbe probe) {
    if (!v->allocation) return rt_new_unique_table(s, v, key, value, type, 1);
    Swiss *t = native_swiss(v);
    uint64_t hash = native_table_hash(t, type, key);
    TableHit hit = v->length ? probe(t, type, key, hash) : (TableHit){(uint32_t)hash & t->mask, UINT32_MAX};
    if (hit.position == UINT32_MAX) {
        if (prepare_native_insert(s, v, type, &hit.slot, hash)) return ERROR;
        t = native_swiss(v);
        hit.position = native_insert_position(t, type, hit.slot, hash);
        native_table_write(t, type, hit.position, key, false);
        ++v->length;
    }
    if (table_item(type)) native_table_write(t, type, hit.position, value, true);
    return OK;
}

NativeTableResult rt_get_unique_table(State *s, const PackedList *v, uint64_t key, uint64_t info, NativeProbe probe) {
    Type type = (Type)info;
    unsigned mode = info >> 32;
    uint32_t pos = UINT32_MAX;
    if (v->length) {
        Swiss *t = native_swiss(v);
        pos = probe(t, type, key, native_table_hash(t, type, key)).position;
    }
    bool found = pos != UINT32_MAX;
    if (mode) return (NativeTableResult){OK, found != (mode == LOOKUP_ABSENT)};
    if (!found) return (NativeTableResult){failure(s, R_ABSENT), 0};
    return (NativeTableResult){OK, native_table_read(native_swiss(v), type, pos, true)};
}


NativeTableResult rt_remove_unique_table(State *s, PackedList *v, uint64_t key, uint64_t info, NativeProbe probe) {
    Type type = (Type)info;
    bool discard = (info >> 32) != 0;
    TableHit hit = {0, UINT32_MAX};
    if (v->length) {
        Swiss *t = native_swiss(v);
        hit = probe(t, type, key, native_table_hash(t, type, key));
    }
    if (hit.position == UINT32_MAX)
        return (NativeTableResult){discard ? OK : failure(s, R_ABSENT), 0};
    Swiss *t = native_swiss(v);
    uint64_t result = discard ? 0 : native_table_read(t, type, hit.position, table_item(type) != 0);
    erase_native_entry(v, t, type, hit);
    return (NativeTableResult){OK, result};
}

#ifndef QS_NATIVE_TEXT_ITEMS
NativeTableStep rt_step_unique_table(const PackedList *v, uint64_t cursor, Type type) {
    uint32_t pos = 0;
    bool found = false;
    if (v->length) {
        Swiss *t = native_swiss(v);
        pos = native_table_next(t, type, (uint32_t)cursor);
        found = pos < t->used;
    }
    return (NativeTableStep){pos + 1, found};
}
#endif

NativeTableResult rt_read_unique_table(State *s, const PackedList *v, uint64_t cursor, uint64_t info) {
    Type type = (Type)info;
    uint32_t pos = (uint32_t)cursor - 1;
    if (!v->allocation || pos >= native_swiss(v)->used || !native_table_live(native_swiss(v), type, pos))
        return (NativeTableResult){failure(s, P_INDEX), 0};
    return (NativeTableResult){OK, native_table_read(native_swiss(v), type, pos, (info >> 32) != 0)};
}

int rt_replace_unique_table(State *s, PackedList *v, uint64_t value, uint64_t cursor, Type type) {
    uint32_t pos = (uint32_t)cursor - 1;
    if (!v->allocation || pos >= native_swiss(v)->used ||
        !native_table_live(native_swiss(v), type, pos) || !table_item(type)) return failure(s, P_INDEX);
    native_table_write(native_swiss(v), type, pos, value, true);
    return OK;
}
