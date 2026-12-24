#ifndef QS_NESTED_LIST_CELLS_H
#define QS_NESTED_LIST_CELLS_H

typedef struct __attribute__((may_alias)) { Allocation *allocation; size_t length; } NestedCell;
_Static_assert(sizeof(NestedCell) == 2 * sizeof(uintptr_t) &&
               sizeof(NestedCell) == sizeof(PackedList) &&
               offsetof(NestedCell, length) == offsetof(PackedList, length) &&
               offsetof(Allocation, data) % _Alignof(NestedCell) == 0,
               "native nested scalar-list cell layout");

static inline NestedCell *nested_cells(PackedList list) {
    return (NestedCell *)(void *)list.allocation->data;
}

#endif
