#define QS_INLINE_HEAP_QUERY
#include "runtime.h"

int rt_new_unique_order(State *s, PackedList *dst, const PackedList *rows, unsigned initialize) {
    size_t count = rows->length < 2 ? 0 : rows->length;
    Allocation *fresh = count ? acquire_unique(s, count * sizeof(uint32_t)) : NULL;
    if (count && !fresh) return failure(s, E_MEMORY);
    if (initialize) {
        uint32_t *indices = fresh ? (uint32_t *)(void *)fresh->data : NULL;
        for (uint32_t j = 0; j < count; ++j) indices[j] = j;
    }
    release_unique_packed(*dst);
    *dst = (PackedList){fresh, count};
    return OK;
}

static void swap_cells(PackedList *list, const RowLayout *layout, size_t capacity,
                       size_t row, size_t opposite) {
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

int rt_sort_unique_rows(State *s, PackedList *list, PackedList *order, const RowLayout *layout) {
    if (list->length < 2) return OK;
    if (order->length != list->length) return failure(s, P_INDEX);
    uint32_t *indices = (uint32_t *)(void *)order->allocation->data;
    uint32_t n = (uint32_t)order->length;
    const uint32_t pending = UINT32_C(1) << 31;
    // The merge sort produces a permutation. Check the index invariant,
    // not ownership, before mutating any row.
    for (uint32_t j = 0; j < n; ++j) {
        uint32_t slot = indices[j] & ~pending;
        if (slot >= n || (indices[slot] & pending)) return failure(s, P_INDEX);
        indices[slot] |= pending;
    }
    size_t capacity = plain_row_capacity(layout, payload_bytes(list->allocation));
    for (uint32_t j = 0; j < n; ++j) {
        uint32_t current = j;
        while (indices[current] & pending) {
            uint32_t next = indices[current] &= ~pending;
            if (next != j) swap_cells(list, layout, capacity, current, next);
            current = next;
        }
    }
    return OK;
}

