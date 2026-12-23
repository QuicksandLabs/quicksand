#define QS_INLINE_HEAP_QUERY
#include "native_swiss.h"

int rt_collect_unique_table(State *s, PackedList *dst, const PackedList *src, Type type, unsigned value) {
    if (!src->length) {rt_drop_unique_packed(dst); return OK;}
    Type cell = value ? table_item(type) : table_key(type);
    size_t width = native_table_width(cell), count = src->length;
    if (count > MAX_HEAP / width) return failure(s, E_MEMORY);
    Allocation *fresh = acquire_unique(s, count * width);
    if (!fresh) return failure(s, E_MEMORY);
    Swiss *t = native_swiss(src);
    if (!(type & FLAT_TABLE) && t->used == count) {
        move_bytes(fresh->data, native_table_cell(t, cell, 0, value != 0), count * width);
    } else {
        size_t written = 0;
        for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1)) {
            move_bytes(fresh->data + written * width, native_table_cell(t, cell, i, value != 0), width);
            ++written;
        }
    }
    release_unique_packed(*dst);
    *dst = (PackedList){fresh, count};
    return OK;
}
