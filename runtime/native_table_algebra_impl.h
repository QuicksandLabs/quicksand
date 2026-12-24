#define QS_INLINE_HEAP_QUERY
#include "native_swiss.h"
#include "table_seed.h"
#include "native_table_storage.h"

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

#ifndef QS_NATIVE_TEXT_ITEMS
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
#endif

#ifdef QS_NATIVE_TEXT_ITEMS
static bool different_native_item(Type type, uint64_t left, uint64_t right) {
    const unsigned char *a = (const unsigned char *)(uintptr_t)left;
    const unsigned char *b = (const unsigned char *)(uintptr_t)right;
    size_t n = whole_text_length(a);
    return n != whole_text_length(b) ||
           (n && compare_bytes(a + TEXT_PREFIX, b + TEXT_PREFIX, n * text_width(type)));
}
#else
#define different_native_item compare_numbers
#endif

uint64_t rt_equal_unique_table(const PackedList *left, const PackedList *right, Type a_type, Type b_type,
                               unsigned negate, NativeProbe probe) {
    bool same = left->length == right->length;
    if (same && left->length) {
        Swiss *a = native_swiss(left), *b = native_swiss(right);
        Type item = table_item(a_type);
        for (uint32_t i = native_table_next(a, a_type, 0); i < a->used; i = native_table_next(a, a_type, i + 1)) {
            uint64_t key = native_table_read(a, a_type, i, false);
            uint32_t at = native_lookup_position(right, b_type, key, probe);
            if (at == UINT32_MAX || (item && different_native_item(item, native_table_read(a, a_type, i, true),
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
    TableStorage layout = native_table_layout(type, native_swiss(src)->mask + 1);
    Allocation *fresh = acquire_unique(s, layout.bytes);
    if (!fresh) return failure(s, E_MEMORY);
    move_bytes(fresh->data, src->allocation->data, layout.bytes);
    size_t length = src->length;
    release_unique_packed(*dst);
    *dst = (PackedList){fresh, length};
    return OK;
}
