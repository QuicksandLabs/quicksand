#define QS_INLINE_HEAP_QUERY
#include "native_swiss.h"
#include "table_seed.h"

static int allocate_native_table(State *s, PackedList *dst, Type type, uint32_t capacity, uint64_t seed) {
    TableStorage layout = table_storage(type, capacity);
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
                     element_bytes(key), swap);
    if (value)
        move_native_cell(native_table_cell(dst, value, i, true), native_table_cell(src, value, j, true),
                         element_bytes(value), swap);
}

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

static int grow_native_to(State *s, PackedList *v, Type type, uint32_t capacity) {
    Swiss *old = native_swiss(v);
    PackedList next = {0};
    if (allocate_native_table(s, &next, type, capacity, old->seed)) return ERROR;
    Swiss *t = native_swiss(&next);
    for (uint32_t i = native_table_next(old, type, 0); i < old->used; i = native_table_next(old, type, i + 1)) {
        uint64_t hash = native_table_hash(t, type, native_table_read(old, type, i, false));
        uint32_t pos = native_insert_position(t, type, table_vacant(t, hash), hash);
        move_native_entry(t, pos, old, i, type, false);
    }
    next.length = v->length;
    release_unique_packed(*v);
    *v = next;
    return OK;
}

static void compact_native_ordered(Swiss *t, Type type) {
    uint32_t written = 0;
    for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1)) {
        if (written != i) move_native_entry(t, written, t, i, type, false);
        ++written;
    }
    t->used = 0;
    reset_table_control(t, (type & FLAT_TABLE) != 0);
    for (uint32_t i = 0; i < written; ++i) {
        uint64_t hash = native_table_hash(t, type, native_table_read(t, type, i, false));
        native_insert_position(t, type, table_vacant(t, hash), hash);
    }
}

static void compact_native_flat(Swiss *t, Type type) {
    for (uint32_t i = 0; i < t->used; ++i)
        set_control(t, i, t->control[i] < CTRL_EMPTY ? CTRL_DELETED : CTRL_EMPTY);
    t->deleted = 0;
    for (uint32_t i = 0; i < t->used; ++i) {
        while (t->control[i] == CTRL_DELETED) {
            uint64_t hash = native_table_hash(t, type, native_table_read(t, type, i, false));
            uint32_t slot = table_vacant(t, hash);
            if (slot != i) {
                bool swap = t->control[slot] == CTRL_DELETED;
                move_native_entry(t, slot, t, i, type, swap);
                if (!swap) set_control(t, i, CTRL_EMPTY);
            }
            set_control(t, slot, (unsigned char)(hash >> 57));
        }
    }
}

static int prepare_native_insert(State *s, PackedList *v, Type type, uint32_t *slot, uint64_t hash) {
    Swiss *t = native_swiss(v);
    uint32_t capacity = t->mask + 1;
    if (v->length >= table_limit(capacity)) {
        if (grow_native_to(s, v, type, 2 * capacity)) return ERROR;
    } else {
        bool packed = !(type & FLAT_TABLE) && t->used == capacity;
        bool crowded = (uint32_t)v->length + t->deleted >= table_limit(capacity);
        if (!packed && (!crowded || t->control[*slot] == CTRL_DELETED ||
            (t->deleted < capacity / 16 && (uint32_t)v->length + t->deleted < t->mask))) return OK;
        if (type & FLAT_TABLE) compact_native_flat(t, type);
        else compact_native_ordered(t, type);
    }
    *slot = table_vacant(native_swiss(v), hash);
    return OK;
}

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
    if (!(type & FLAT_TABLE)) table_dead(t)[hit.position / 64] |= UINT64_C(1) << (hit.position % 64);
    if (table_can_empty(t, hit.slot)) set_control(t, hit.slot, CTRL_EMPTY);
    else {
        ++t->deleted;
        set_control(t, hit.slot, CTRL_DELETED);
    }
    if (!--v->length) {
        reset_table_control(t, (type & FLAT_TABLE) != 0);
        if (!(type & FLAT_TABLE)) t->used = 0;
    }
    return (NativeTableResult){OK, result};
}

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

/* Preflight the final capacity before an update mutates any existing row.
 * Once the single possible allocation succeeds, insertion and compaction
 * are infallible for the proven count. No retained owner or transaction
 * clone is needed. */
static int reserve_native_table(State *s, PackedList *v, Type type, size_t count) {
    if (!count) return OK;
    uint32_t capacity = table_capacity(count);
    if (!capacity) return failure(s, E_MEMORY);
    if (v->allocation) {
        if (native_swiss(v)->mask + 1 >= capacity) return OK;
        return grow_native_to(s, v, type, capacity);
    }
    uint64_t seed = 0;
    if (next_seed(s, &seed)) return ERROR;
    return allocate_native_table(s, v, type, capacity, seed);
}

static uint32_t native_lookup_position(const PackedList *v, Type type, uint64_t key, NativeProbe probe) {
    if (!v->length) return UINT32_MAX;
    Swiss *t = native_swiss(v);
    return probe(t, type, key, native_table_hash(t, type, key)).position;
}

static size_t native_union_count(const PackedList *left, const PackedList *right, Type type, NativeProbe probe) {
    size_t count = left->length;
    if (!right->length) return count;
    Swiss *t = native_swiss(right);
    for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1))
        count += native_lookup_position(left, type, native_table_read(t, type, i, false), probe) == UINT32_MAX;
    return count;
}

static int native_add_all(State *s, PackedList *dst, const PackedList *source, Type type, NativeProbe probe) {
    if (!source->length) return OK;
    Swiss *t = native_swiss(source);
    for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1)) {
        uint64_t key = native_table_read(t, type, i, false);
        uint64_t value = table_item(type) ? native_table_read(t, type, i, true) : 0;
        if (rt_put_unique_table(s, dst, key, value, type, probe)) return ERROR;
    }
    return OK;
}

int rt_update_unique_table(State *s, PackedList *dst, const PackedList *other, Type type, NativeProbe probe) {
    if (!other->length || dst == other) return OK;
    size_t count = native_union_count(dst, other, type, probe);
    if (reserve_native_table(s, dst, type, count)) return ERROR;
    return native_add_all(s, dst, other, type, probe);
}

int rt_combine_unique_table(State *s, PackedList *dst, const PackedList *left, const PackedList *right,
                            uint64_t info, NativeProbe probe) {
    Type type = (Type)info;
    unsigned mode = info >> 32;
    PackedList out = {0};
    if (mode == TABLE_UNION) {
        size_t count = native_union_count(left, right, type, probe);
        if (reserve_native_table(s, &out, type, count)) return ERROR;
        if (native_add_all(s, &out, left, type, probe) || native_add_all(s, &out, right, type, probe)) goto fail;
    } else if (left->length) {
        Swiss *t = native_swiss(left);
        size_t count = 0;
        for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1)) {
            uint64_t key = native_table_read(t, type, i, false);
            bool found = native_lookup_position(right, type, key, probe) != UINT32_MAX;
            count += found == (mode == TABLE_INTERSECTION);
        }
        if (reserve_native_table(s, &out, type, count)) return ERROR;
        for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1)) {
            uint64_t key = native_table_read(t, type, i, false);
            bool found = native_lookup_position(right, type, key, probe) != UINT32_MAX;
            if (found != (mode == TABLE_INTERSECTION)) continue;
            if (rt_put_unique_table(s, &out, key, 0, type, probe)) goto fail;
        }
    }
    release_unique_packed(*dst);
    *dst = out;
    return OK;
fail:
    release_unique_packed(out);
    return ERROR;
}

uint64_t rt_equal_unique_table(const PackedList *left, const PackedList *right, Type a_type, Type b_type,
                               unsigned negate, NativeProbe probe) {
    bool same = left->length == right->length;
    if (same && left->length) {
        Swiss *a = native_swiss(left), *b = native_swiss(right);
        Type item = table_item(a_type);
        for (uint32_t i = native_table_next(a, a_type, 0); i < a->used; i = native_table_next(a, a_type, i + 1)) {
            uint64_t key = native_table_read(a, a_type, i, false);
            uint32_t at = native_lookup_position(right, b_type, key, probe);
            if (at == UINT32_MAX || (item && compare_numbers(item, native_table_read(a, a_type, i, true),
                                                            native_table_read(b, b_type, at, true)))) {
                same = false;
                break;
            }
        }
    }
    return same != (negate != 0);
}

int rt_clone_unique_table(State *s, PackedList *dst, const PackedList *src, Type type) {
    if (!src->length) {rt_drop_unique_packed(dst); return OK;}
    TableStorage layout = table_storage(type, native_swiss(src)->mask + 1);
    Allocation *fresh = acquire_unique(s, layout.bytes);
    if (!fresh) return failure(s, E_MEMORY);
    move_bytes(fresh->data, src->allocation->data, layout.bytes);
    size_t length = src->length;
    release_unique_packed(*dst);
    *dst = (PackedList){fresh, length};
    return OK;
}
