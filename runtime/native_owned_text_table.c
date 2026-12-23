#define QS_INLINE_HEAP_QUERY
#define QS_NATIVE_TEXT_KEYS
#define native_table_hash native_owned_text_table_hash
#include "native_swiss.h"
#include "table_seed.h"
#include "native_table_storage.h"
#include "native_table_mutations.h"
#include "text_header_transfer.h"

/* An owning key table has the same native two-word handle and packed
 * header-pointer column as a static key table. Its destructor is chosen
 * by the compiler; no allocation or cell carries an ownership tag. */
void rt_drop_native_owned_text_table(PackedList *table, Type type) {
    if (table->length) {
        Swiss *t = native_swiss(table);
        for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1))
            release_unique_whole_text((unsigned char *)(uintptr_t)native_table_read(t, type, i, false));
    }
    rt_drop_unique_packed(table);
}

void rt_move_native_owned_text_table(PackedList *dst, PackedList *src, Type type) {
    if (dst == src) return;
    rt_drop_native_owned_text_table(dst, type);
    *dst = *src;
    *src = (PackedList){0};
}

int rt_new_native_owned_text_table(State *s, PackedList *dst, unsigned char **owned_key,
                                   uint64_t value, Type type, unsigned reserve) {
    uint32_t capacity = table_capacity(reserve);
    if (!capacity) return failure(s, E_MEMORY);
    uint64_t seed = 0;
    if (next_seed(s, &seed)) return ERROR;
    PackedList next = {0};
    if (allocate_native_table(s, &next, type, capacity, seed)) return ERROR;
    Swiss *t = native_swiss(&next);
    uint64_t key = (uintptr_t)*owned_key, hash = native_table_hash(t, type, key);
    uint32_t pos = native_insert_position(t, type, (uint32_t)hash & t->mask, hash);
    native_table_write(t, type, pos, (uintptr_t)take_text_header(owned_key), false);
    if (table_item(type)) native_table_write(t, type, pos, value, true);
    next.length = 1;
    rt_move_native_owned_text_table(dst, &next, type);
    return OK;
}

int rt_put_native_owned_text_table(State *s, PackedList *v, unsigned char **owned_key,
                                   uint64_t value, Type type, NativeProbe probe) {
    if (!v->allocation) return rt_new_native_owned_text_table(s, v, owned_key, value, type, 1);
    Swiss *t = native_swiss(v);
    uint64_t key = (uintptr_t)*owned_key, hash = native_table_hash(t, type, key);
    TableHit hit = v->length ? probe(t, type, key, hash) : (TableHit){(uint32_t)hash & t->mask, UINT32_MAX};
    if (hit.position == UINT32_MAX) {
        // Failure leaves the input owner unchanged. After preflight the
        // operation cannot fail and exactly one owner receives the header.
        if (prepare_native_insert(s, v, type, &hit.slot, hash)) return ERROR;
        t = native_swiss(v);
        hit.position = native_insert_position(t, type, hit.slot, hash);
        native_table_write(t, type, hit.position, (uintptr_t)take_text_header(owned_key), false);
        ++v->length;
    } else release_unique_whole_text(take_text_header(owned_key));
    if (table_item(type)) native_table_write(t, type, hit.position, value, true);
    return OK;
}

NativeTableResult rt_get_native_owned_text_table(State *s, const PackedList *v, uint64_t key,
                                                  uint64_t info, NativeProbe probe) {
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

/* Equality only borrows both tables. The nullable header probe can also
 * read a static-key table without changing its representation. */
uint64_t rt_equal_native_owned_text_table(const PackedList *left, const PackedList *right,
                                          Type a_type, Type b_type, unsigned negate, NativeProbe probe) {
    bool same = left->length == right->length;
    if (same && left->length) {
        Swiss *a = native_swiss(left), *b = native_swiss(right);
        Type item = table_item(a_type);
        for (uint32_t i = native_table_next(a, a_type, 0); i < a->used; i = native_table_next(a, a_type, i + 1)) {
            uint64_t key = native_table_read(a, a_type, i, false);
            uint32_t at = probe(b, b_type, key, native_table_hash(b, b_type, key)).position;
            if (at == UINT32_MAX || (item && compare_numbers(item, native_table_read(a, a_type, i, true),
                                                            native_table_read(b, b_type, at, true)))) {
                same = false;
                break;
            }
        }
    }
    return same != (negate != 0);
}

NativeTableResult rt_remove_native_owned_text_table(State *s, PackedList *v, uint64_t key,
                                                     uint64_t info, NativeProbe probe) {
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
    uint64_t result = !discard && table_item(type) ? native_table_read(t, type, hit.position, true) : 0;
    unsigned char *header = (unsigned char *)(uintptr_t)native_table_read(t, type, hit.position, false);
    erase_native_entry(v, t, type, hit);
    release_unique_whole_text(header);
    return (NativeTableResult){OK, result};
}

int rt_clone_native_owned_text_table(State *s, PackedList *dst, const PackedList *src, Type type) {
    if (!src->length) {
        rt_drop_native_owned_text_table(dst, type);
        return OK;
    }
    Swiss *old = native_swiss(src);
    PackedList next = {0};
    if (allocate_native_table(s, &next, type, old->mask + 1, old->seed)) return ERROR;
    Swiss *t = native_swiss(&next);
    size_t width = text_width(table_key(type));
    for (uint32_t i = native_table_next(old, type, 0); i < old->used; i = native_table_next(old, type, i + 1)) {
        const unsigned char *source = (const unsigned char *)(uintptr_t)native_table_read(old, type, i, false);
        unsigned char *header = NULL;
        if (source) {
            size_t length = whole_text_length(source);
            if (length >= (MAX_HEAP - TEXT_PREFIX) / width) {
                failure(s, E_MEMORY);
                goto failed;
            }
            size_t bytes = TEXT_PREFIX + (length + 1) * width;
            Allocation *fresh = acquire_unique(s, bytes);
            if (!fresh) { failure(s, E_MEMORY); goto failed; }
            header = fresh->data;
            move_bytes(header, source, bytes);
        }
        uint64_t hash = native_table_hash(t, type, (uintptr_t)header);
        uint32_t pos = native_insert_position(t, type, table_vacant(t, hash), hash);
        native_table_write(t, type, pos, (uintptr_t)header, false);
        if (table_item(type)) native_table_write(t, type, pos, native_table_read(old, type, i, true), true);
        ++next.length;
    }
    rt_move_native_owned_text_table(dst, &next, type);
    return OK;
failed:
    rt_drop_native_owned_text_table(&next, type);
    return ERROR;
}
