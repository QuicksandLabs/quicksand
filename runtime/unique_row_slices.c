#include "runtime.h"
#include "scalar_cell.h"
#include "slice_layout.h"

/* Window copies preserve a statically known physical row layout. Keep
 * the window-specific traversal separate from whole-list clone/extend
 * so linking a slice does not alter unrelated row mutation kernels. */
static void copy_snapshot_window(PackedList *dst, const PackedList *src, size_t first,
                                 const RowLayout *layout, size_t count) {
    if (!count) return;
    size_t to_capacity = plain_row_capacity(layout, payload_bytes(dst->allocation));
    size_t from_capacity = plain_row_capacity(layout, payload_bytes(src->allocation));
    unsigned char *to = dst->allocation->data;
    const unsigned char *from = src->allocation->data;
    if (layout->block == 1) {
        move_bytes(to, from + first * layout->pitch, count * layout->pitch);
        return;
    }
    for (unsigned j = 0; j < layout->count; ++j) {
        size_t width = layout->columns[j].width;
        if (!layout->block)
            move_bytes(to + plain_row_column(layout, to_capacity, 0, j),
                       from + plain_row_column(layout, from_capacity, first, j), count * width);
        else for (size_t k = 0; k < count; ++k)
            move_bytes(to + plain_row_column(layout, to_capacity, k, j),
                       from + plain_row_column(layout, from_capacity, first + k, j), width);
    }
}

int rt_snapshot_unique_rows(State *s, PackedList *dst, const PackedList *src, const int64_t *bounds,
                            unsigned flags, const RowLayout *layout) {
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    PackedList copy = {0};
    if (rt_new_unique_rows(s, &copy, layout, w.length)) return ERROR;
    copy_snapshot_window(&copy, src, w.first, layout, w.length);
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

int rt_view_anchored_rows(State *s, RowWindow *dst, const PackedList *src, const int64_t *bounds,
                          unsigned flags, const RowLayout *layout) {
    (void)layout;
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    *dst = (RowWindow){w.first, w.length};
    return OK;
}

int rt_read_anchored_row(State *s, uint64_t *dst, const PackedList *owner, const RowWindow *view,
                        uint64_t raw, const RowLayout *layout, unsigned flags) {
    int64_t pos = signed_bits(raw + (flags & RELATIVE ? view->length : 0));
    if (pos < 0 || (uint64_t)pos >= view->length) return failure(s, P_INDEX);
    size_t row = view->first + (size_t)pos;
    size_t capacity = plain_row_capacity(layout, payload_bytes(owner->allocation));
    const RowLeaf *leaves = row_leaves(layout);
    unsigned column = flags / ROW_COLUMN;
    unsigned first = column ? layout->columns[column - 1].first : 0;
    unsigned count = column ? layout->columns[column - 1].slots : layout->slots;
    for (unsigned j = 0; j < count; ++j) {
        const RowLeaf *leaf = leaves + first + j;
        size_t offset = plain_row_column(layout, capacity, row, leaf->column) + leaf->offset;
        dst[j] = scalar_cell_bits(owner->allocation->data + offset, leaf->type);
    }
    return OK;
}

int rt_subview_aos_rows(State *s, BorrowedSpan *dst, const BorrowedSpan *src, const int64_t *bounds,
                         unsigned flags, const RowLayout *layout) {
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->data;
    if (w.first && data) data += (size_t)w.first * layout->pitch;
    *dst = (BorrowedSpan){data, w.length};
    return OK;
}

int rt_subview_anchored_rows(State *s, RowWindow *dst, const RowWindow *src, const int64_t *bounds,
                              unsigned flags, const RowLayout *layout) {
    (void)layout;
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    *dst = (RowWindow){src->first + w.first, w.length};
    return OK;
}

int rt_snapshot_aos_row_span(State *s, PackedList *dst, const BorrowedSpan *src, const int64_t *bounds,
                             unsigned flags, const RowLayout *layout) {
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    PackedList copy = {0};
    if (rt_new_unique_rows(s, &copy, layout, w.length)) return ERROR;
    if (w.length) move_bytes(copy.allocation->data, src->data + (size_t)w.first * layout->pitch,
                             (size_t)w.length * layout->pitch);
    copy.length = w.length;
    rt_move_unique_packed(dst, &copy);
    return OK;
}

// The source anchor is compiler-known. The temporary packet contains the
// existing logical window (first/count) and the two new slice bounds.
int rt_snapshot_anchored_rows(State *s, PackedList *dst, const PackedList *owner, const int64_t *packet,
                              unsigned flags, const RowLayout *layout) {
    SliceWindow w;
    Reason reason = contiguous_window((uint32_t)packet[1], packet[2], packet[3], flags, &w);
    if (reason != R_OK) return failure(s, reason);
    PackedList copy = {0};
    if (rt_new_unique_rows(s, &copy, layout, w.length)) return ERROR;
    copy_snapshot_window(&copy, owner, (size_t)packet[0] + w.first, layout, w.length);
    copy.length = w.length;
    rt_move_unique_packed(dst, &copy);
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

