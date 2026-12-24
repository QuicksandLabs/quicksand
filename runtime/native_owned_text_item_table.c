#define QS_INLINE_HEAP_QUERY
#define QS_NATIVE_TEXT_ITEMS
#include "native_swiss.h"
#include "table_seed.h"
#include "native_table_storage.h"
#include "native_table_mutations.h"
#include "text_header_transfer.h"

/* Scalar key, unique whole-string item. Type and ownership are static
 * compiler facts; the table stores only its native cells. */
void rt_drop_native_owned_item_table(PackedList *table, Type type) {
    if (table->length) {
        Swiss *t = native_swiss(table);
        for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1))
            release_unique_whole_text((unsigned char *)(uintptr_t)native_table_read(t, type, i, true));
    }
    rt_drop_unique_packed(table);
}

void rt_move_native_owned_item_table(PackedList *dst, PackedList *src, Type type) {
    if (dst == src) return;
    rt_drop_native_owned_item_table(dst, type);
    *dst = *src;
    *src = (PackedList){0};
}

int rt_new_native_owned_item_table(State *s, PackedList *dst, uint64_t key,
                                   unsigned char **item, Type type, unsigned reserve) {
    uint32_t capacity = table_capacity(reserve);
    if (!capacity) return failure(s, E_MEMORY);
    uint64_t seed = 0;
    if (next_seed(s, &seed)) return ERROR;
    PackedList next = {0};
    if (allocate_native_table(s, &next, type, capacity, seed)) return ERROR;
    Swiss *t = native_swiss(&next);
    uint64_t hash = native_table_hash(t, type, key);
    uint32_t pos = native_insert_position(t, type, (uint32_t)hash & t->mask, hash);
    native_table_write(t, type, pos, key, false);
    native_table_write(t, type, pos, (uintptr_t)take_text_header(item), true);
    next.length = 1;
    rt_move_native_owned_item_table(dst, &next, type);
    return OK;
}

static void replace_owned_item(Swiss *t, Type type, uint32_t pos, unsigned char **item) {
    unsigned char *stored = (unsigned char *)(uintptr_t)native_table_read(t, type, pos, true);
    unsigned char *old = exchange_text_header(&stored, item);
    native_table_write(t, type, pos, (uintptr_t)stored, true);
    release_unique_whole_text(old);
}

int rt_put_native_owned_item_table(State *s, PackedList *v, uint64_t key,
                                   unsigned char **item, Type type, NativeProbe probe) {
    if (!v->allocation) return rt_new_native_owned_item_table(s, v, key, item, type, 1);
    Swiss *t = native_swiss(v);
    uint64_t hash = native_table_hash(t, type, key);
    TableHit hit = v->length ? probe(t, type, key, hash) : (TableHit){(uint32_t)hash & t->mask, UINT32_MAX};
    if (hit.position == UINT32_MAX) {
        // No transfer until all allocation that can fail has completed.
        if (prepare_native_insert(s, v, type, &hit.slot, hash)) return ERROR;
        t = native_swiss(v);
        hit.position = native_insert_position(t, type, hit.slot, hash);
        native_table_write(t, type, hit.position, key, false);
        native_table_write(t, type, hit.position, (uintptr_t)take_text_header(item), true);
        ++v->length;
    } else replace_owned_item(t, type, hit.position, item);
    return OK;
}

int rt_replace_native_owned_item_table(State *s, PackedList *v, unsigned char **item, uint64_t cursor, Type type) {
    uint32_t pos = (uint32_t)cursor - 1;
    if (!v->allocation || pos >= native_swiss(v)->used ||
        !native_table_live(native_swiss(v), type, pos)) return failure(s, P_INDEX);
    replace_owned_item(native_swiss(v), type, pos, item);
    return OK;
}

int rt_remove_native_owned_item_table(State *s, PackedList *v, uint64_t key,
                                      uint64_t info, NativeProbe probe, unsigned char **out) {
    Type type = (Type)info;
    bool discard = (info >> 32) != 0;
    TableHit hit = {0, UINT32_MAX};
    if (v->length) {
        Swiss *t = native_swiss(v);
        hit = probe(t, type, key, native_table_hash(t, type, key));
    }
    if (hit.position == UINT32_MAX) return discard ? OK : failure(s, R_ABSENT);
    Swiss *t = native_swiss(v);
    unsigned char *header = (unsigned char *)(uintptr_t)native_table_read(t, type, hit.position, true);
    erase_native_entry(v, t, type, hit);
    if (discard) {
        release_unique_whole_text(header);
        header = NULL;
    }
    release_unique_whole_text(exchange_text_header(out, &header));
    return OK;
}

int rt_clone_native_owned_item_table(State *s, PackedList *dst, const PackedList *src, Type type) {
    if (!src->length) {
        rt_drop_native_owned_item_table(dst, type);
        return OK;
    }
    Swiss *old = native_swiss(src);
    PackedList next = {0};
    if (allocate_native_table(s, &next, type, old->mask + 1, old->seed)) return ERROR;
    Swiss *t = native_swiss(&next);
    size_t width = text_width(table_item(type));
    for (uint32_t i = native_table_next(old, type, 0); i < old->used; i = native_table_next(old, type, i + 1)) {
        const unsigned char *source = (const unsigned char *)(uintptr_t)native_table_read(old, type, i, true);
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
        uint64_t key = native_table_read(old, type, i, false), hash = native_table_hash(t, type, key);
        uint32_t pos = native_insert_position(t, type, table_vacant(t, hash), hash);
        native_table_write(t, type, pos, key, false);
        native_table_write(t, type, pos, (uintptr_t)header, true);
        ++next.length;
    }
    rt_move_native_owned_item_table(dst, &next, type);
    return OK;
failed:
    rt_drop_native_owned_item_table(&next, type);
    return ERROR;
}
