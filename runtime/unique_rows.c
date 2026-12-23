#define QS_INLINE_HEAP_QUERY
#include "runtime.h"
#include "scalar_cell.h"
#include "slice_layout.h"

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
                if (remap) __builtin_memmove(to, from, list->length * column->width);
                else move_bytes(to, from, list->length * column->width);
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

static bool row_position(const PackedList *list, uint64_t raw, unsigned flags, size_t *out) {
    int64_t index = signed_bits(raw + (flags & RELATIVE ? list->length : 0));
    if (index < 0 || (uint64_t)index >= list->length) return false;
    *out = (size_t)index;
    return true;
}

static void read_cells(uint64_t *dst, const PackedList *list, size_t row,
                       const RowLayout *layout, unsigned column) {
    size_t capacity = plain_row_capacity(layout, payload_bytes(list->allocation));
    const RowLeaf *leaves = row_leaves(layout);
    unsigned first = column ? layout->columns[column - 1].first : 0;
    unsigned count = column ? layout->columns[column - 1].slots : layout->slots;
    for (unsigned j = 0; j < count; ++j) {
        const RowLeaf *leaf = leaves + first + j;
        size_t offset = plain_row_column(layout, capacity, row, leaf->column) + leaf->offset;
        dst[j] = scalar_cell_bits(list->allocation->data + offset, leaf->type);
    }
}

static void write_cells(PackedList *list, size_t row, const RowLayout *layout,
                        unsigned column, const uint64_t *input) {
    size_t capacity = plain_row_capacity(layout, payload_bytes(list->allocation));
    const RowLeaf *leaves = row_leaves(layout);
    unsigned first = column ? layout->columns[column - 1].first : 0;
    unsigned count = column ? layout->columns[column - 1].slots : layout->slots;
    for (unsigned j = 0; j < count; ++j) {
        const RowLeaf *leaf = leaves + first + j;
        size_t offset = plain_row_column(layout, capacity, row, leaf->column) + leaf->offset;
        store_scalar_cell(list->allocation->data + offset, input[j], leaf->type);
    }
}

int rt_read_unique_row(State *s, uint64_t *dst, const PackedList *list, uint64_t raw,
                       const RowLayout *layout, unsigned flags) {
    size_t pos;
    if (!row_position(list, raw, flags, &pos)) return failure(s, P_INDEX);
    read_cells(dst, list, pos, layout, flags / ROW_COLUMN);
    return OK;
}

int rt_write_unique_row(State *s, PackedList *list, const uint64_t *input, uint64_t raw,
                        const RowLayout *layout, unsigned flags) {
    size_t pos;
    if (!row_position(list, raw, flags, &pos)) return failure(s, P_INDEX);
    write_cells(list, pos, layout, flags / ROW_COLUMN, input);
    return OK;
}

static void shift_cells(PackedList *list, const RowLayout *layout, size_t start, size_t count, bool right) {
    if (!count) return;
    size_t capacity = plain_row_capacity(layout, payload_bytes(list->allocation));
    unsigned char *data = list->allocation->data;
    if (layout->block == 1) {
        unsigned char *from = data + start * layout->pitch;
        unsigned char *to = right ? from + layout->pitch : from - layout->pitch;
        __builtin_memmove(to, from, count * layout->pitch);
        return;
    }
    for (unsigned j = 0; j < layout->count; ++j) {
        size_t width = layout->columns[j].width;
        if (!layout->block) {
            unsigned char *from = data + plain_row_column(layout, capacity, start, j);
            unsigned char *to = right ? from + width : from - width;
            __builtin_memmove(to, from, count * width);
        } else for (size_t k = 0; k < count; ++k) {
            size_t row = right ? start + count - 1 - k : start + k;
            size_t dst = right ? row + 1 : row - 1;
            unsigned char *from = data + plain_row_column(layout, capacity, row, j);
            unsigned char *to = data + plain_row_column(layout, capacity, dst, j);
            move_bytes(to, from, width);
        }
    }
}

int rt_insert_unique_row(State *s, PackedList *list, const uint64_t *input, uint64_t raw,
                         const RowLayout *layout, unsigned flags) {
    int64_t pos = signed_bits(raw + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (uint64_t)pos > list->length) return failure(s, P_INDEX);
    if (reserve_rows(s, list, layout, 1)) return ERROR;
    shift_cells(list, layout, (size_t)pos, list->length - (size_t)pos, true);
    write_cells(list, (size_t)pos, layout, 0, input);
    ++list->length;
    return OK;
}

int rt_remove_unique_row(State *s, uint64_t *output, PackedList *list, uint64_t raw,
                         const RowLayout *layout, unsigned flags) {
    size_t pos;
    if (flags & ROW_LAST) {
        if (!list->length) return failure(s, P_INDEX);
        pos = list->length - 1;
    } else if (!row_position(list, raw, flags, &pos)) return failure(s, P_INDEX);
    read_cells(output, list, pos, layout, 0);
    shift_cells(list, layout, pos + 1, list->length - pos - 1, false);
    --list->length;
    return OK;
}

// Layout compatibility (same leaves and column shapes) is established by
// the compiler. Only the physical blocking policy can differ.
static void copy_rows(PackedList *dst, const PackedList *src, size_t start, size_t first,
                      const RowLayout *out, const RowLayout *in, size_t count) {
    if (!count) return;
    size_t out_capacity = plain_row_capacity(out, payload_bytes(dst->allocation));
    size_t in_capacity = plain_row_capacity(in, payload_bytes(src->allocation));
    unsigned char *to = dst->allocation->data;
    const unsigned char *from = src->allocation->data;
    if (out->block == 1 && in->block == 1) {
        move_bytes(to + start * out->pitch, from + first * in->pitch, count * out->pitch);
        return;
    }
    for (unsigned j = 0; j < out->count; ++j) {
        size_t width = out->columns[j].width;
        if (!out->block && !in->block) {
            move_bytes(to + plain_row_column(out, out_capacity, start, j),
                       from + plain_row_column(in, in_capacity, first, j), count * width);
        } else for (size_t k = 0; k < count; ++k) {
            move_bytes(to + plain_row_column(out, out_capacity, start + k, j),
                       from + plain_row_column(in, in_capacity, first + k, j), width);
        }
    }
}

int rt_clone_unique_rows(State *s, PackedList *dst, const PackedList *src, const RowLayout *layout) {
    PackedList copy = {0};
    if (rt_new_unique_rows(s, &copy, layout, src->length)) return ERROR;
    copy_rows(&copy, src, 0, 0, layout, layout, src->length);
    copy.length = src->length;
    rt_move_unique_packed(dst, &copy);
    return OK;
}

int rt_extend_unique_rows(State *s, PackedList *dst, const PackedList *src,
                         const RowLayout *out, const RowLayout *in) {
    size_t old = dst->length, extra = src->length;
    if (reserve_rows(s, dst, out, extra)) return ERROR;
    copy_rows(dst, src, old, 0, out, in, extra);
    dst->length = old + extra;
    return OK;
}

int rt_snapshot_unique_rows(State *s, PackedList *dst, const PackedList *src, const int64_t *bounds,
                            unsigned flags, const RowLayout *layout) {
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    PackedList copy = {0};
    if (rt_new_unique_rows(s, &copy, layout, w.length)) return ERROR;
    copy_rows(&copy, src, 0, w.first, layout, layout, w.length);
    copy.length = w.length;
    rt_move_unique_packed(dst, &copy);
    return OK;
}

int rt_view_unique_aos_rows(State *s, BorrowedSpan *dst, const PackedList *src, const int64_t *bounds,
                           unsigned flags, const RowLayout *layout) {
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->allocation ? src->allocation->data : NULL;
    if (w.first && data) data += (size_t)w.first * layout->pitch;
    *dst = (BorrowedSpan){data, w.length};
    return OK;
}

int rt_read_aos_row_span(State *s, uint64_t *dst, const BorrowedSpan *span, uint64_t raw,
                        const RowLayout *layout, unsigned flags) {
    int64_t pos = signed_bits(raw + (flags & RELATIVE ? span->length : 0));
    if (pos < 0 || (uint64_t)pos >= span->length) return failure(s, P_INDEX);
    const unsigned char *row = span->data + (size_t)pos * layout->pitch;
    const RowLeaf *leaves = row_leaves(layout);
    unsigned column = flags / ROW_COLUMN;
    unsigned first = column ? layout->columns[column - 1].first : 0;
    unsigned count = column ? layout->columns[column - 1].slots : layout->slots;
    for (unsigned j = 0; j < count; ++j) {
        RowLeaf leaf = leaves[first + j];
        dst[j] = scalar_cell_bits(row + layout->columns[leaf.column].offset + leaf.offset, leaf.type);
    }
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
