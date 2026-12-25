#ifndef QS_ROW_SNAPSHOT_COPY_H
#define QS_ROW_SNAPSHOT_COPY_H

/* Window copies preserve a statically known physical row layout. Keep
 * the window-specific traversal separate from whole-list clone/extend
 * so linking a slice does not alter unrelated row mutation kernels. */
static inline void copy_snapshot_window(PackedList *dst, const PackedList *src, size_t first,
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

#endif
