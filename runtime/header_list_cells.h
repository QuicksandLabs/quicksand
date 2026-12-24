#ifndef QS_HEADER_LIST_CELLS_H
#define QS_HEADER_LIST_CELLS_H

/* The allocator's payload is pointer-aligned raw storage. An alias-safe
 * cell type permits the native pointer load/store directly. */
typedef unsigned char *HeaderCell __attribute__((may_alias));
_Static_assert(sizeof(HeaderCell) == sizeof(uintptr_t) && offsetof(Allocation, data) % _Alignof(HeaderCell) == 0,
               "native text header cell alignment");

static inline HeaderCell *header_cells(PackedList list) {
    return (HeaderCell *)(void *)list.allocation->data;
}

static inline unsigned char *header_cell(PackedList list, size_t index) {
    return header_cells(list)[index];
}

#endif
