#define QS_INLINE_HEAP_QUERY
#include "runtime.h"
#include "scalar_cell.h"

/* Only statically selected plain rows use this ABI. All row leaves are
 * scalar, with layout and ownership determined by the compiler. The owner
 * has exactly the same two words as a packed scalar list. */
int rt_new_unique_rows(State *s, PackedList *dst, const RowLayout *layout, size_t capacity) {
    size_t bytes = plain_row_payload(layout, capacity);
    Allocation *fresh = bytes && bytes != SIZE_MAX ? acquire_unique(s, bytes) : NULL;
    if (capacity && !fresh) return failure(s, E_MEMORY);
    release_unique_packed(*dst);
    *dst = (PackedList){.allocation = fresh};
    return OK;
}

static int reserve_rows(State *s, PackedList *list, const RowLayout *layout, size_t extra) {
    if (extra > MAX_LENGTH - list->length) return failure(s, E_MEMORY);
    size_t needed = list->length + extra;
    Allocation *old = list->allocation;
    size_t old_capacity = old ? plain_row_capacity(layout, payload_bytes(old)) : 0;
    if (needed <= old_capacity) return OK;
    size_t capacity = extra && needed < 2 * list->length ? 2 * list->length : needed;
    size_t available = available_heap(s);
    bool remap = old && !s->region && direct_block(old);
    if (remap) available += allocated_bytes(old);
    size_t bytes = plain_row_payload(layout, capacity);
    if (bytes == SIZE_MAX || block_bytes(bytes) > available)
        bytes = plain_row_payload(layout, needed);
    if (bytes == SIZE_MAX) return failure(s, E_MEMORY);
    Allocation *fresh = remap ? grow_unique_direct(s, old, bytes) : acquire_unique(s, bytes);
    if (!fresh) return failure(s, E_MEMORY);
    if (list->length) {
        if (layout->block) {
            if (!remap) {
                size_t used = plain_row_payload(layout, list->length);
                move_bytes(fresh->data, old->data, used);
            }
        } else {
            size_t new_capacity = plain_row_capacity(layout, payload_bytes(fresh));
            // A remap can overlap the old columns. Move them backwards
            // from the end so an expanded column never overwrites input.
            for (unsigned j = layout->count; j-- > 0;) {
                const RowColumn *column = layout->columns + j;
                unsigned char *from = (remap ? fresh : old)->data + old_capacity * column->offset;
                unsigned char *to = fresh->data + new_capacity * column->offset;
                move_bytes(to, from, list->length * column->width);
            }
        }
    }
    if (!remap) release_unique_packed(*list);
    list->allocation = fresh;
    return OK;
}

int rt_push_unique_rows(State *s, PackedList *list, const RowLayout *layout, const uint64_t *input) {
    if (reserve_rows(s, list, layout, 1)) return ERROR;
    size_t capacity = plain_row_capacity(layout, payload_bytes(list->allocation));
    const RowLeaf *leaves = row_leaves(layout);
    for (unsigned j = 0; j < layout->slots; ++j) {
        const RowLeaf *leaf = leaves + j;
        size_t offset = plain_row_column(layout, capacity, list->length, leaf->column) + leaf->offset;
        store_scalar_cell(list->allocation->data + offset, input[j], leaf->type);
    }
    ++list->length;
    return OK;
}

int rt_reverse_unique_rows(State *s, PackedList *list, const RowLayout *layout) {
    (void)s;
    if (list->length < 2) return OK;
    size_t capacity = plain_row_capacity(layout, payload_bytes(list->allocation));
    for (size_t row = 0; row < list->length / 2; ++row) {
        size_t opposite = list->length - 1 - row;
        for (unsigned j = 0; j < layout->count; ++j) {
            unsigned char *a = list->allocation->data + plain_row_column(layout, capacity, row, j);
            unsigned char *b = list->allocation->data + plain_row_column(layout, capacity, opposite, j);
            for (unsigned k = 0; k < layout->columns[j].width; ++k) {
                unsigned char saved = a[k];
                a[k] = b[k];
                b[k] = saved;
            }
        }
    }
    return OK;
}
