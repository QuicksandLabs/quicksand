#include "nested_list_api.h"

typedef struct __attribute__((may_alias)) { Allocation *allocation; size_t length; } NestedCell;
_Static_assert(sizeof(NestedCell) == 2 * sizeof(uintptr_t) &&
               sizeof(NestedCell) == sizeof(PackedList) &&
               offsetof(NestedCell, length) == offsetof(PackedList, length) &&
               offsetof(Allocation, data) % _Alignof(NestedCell) == 0,
               "native nested scalar-list cell layout");

static inline NestedCell *nested_cells(PackedList list) {
    return (NestedCell *)(void *)list.allocation->data;
}

static void release_nested_list(PackedList list) {
    for (size_t j = 0; j < list.length; ++j)
        release_unique_packed((PackedList){.allocation = nested_cells(list)[j].allocation});
    release_unique_packed(list);
}

void rt_drop_nested_list(PackedList *list) {
    release_nested_list(*list);
    *list = (PackedList){0};
}

void rt_move_nested_list(PackedList *dst, PackedList *src) {
    if (dst == src) return;
    release_nested_list(*dst);
    *dst = *src;
    *src = (PackedList){0};
}

void rt_release_nested_list_frame(const void *slots, size_t count) {
    const PackedList *lists = slots;
    for (size_t j = 0; j < count; ++j) release_nested_list(lists[j]);
}

int rt_new_nested_list(State *s, PackedList *dst, unsigned capacity) {
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *buffer = capacity ? acquire_unique(s, capacity * sizeof(NestedCell)) : NULL;
    if (capacity && !buffer) return failure(s, E_MEMORY);
    release_nested_list(*dst);
    *dst = (PackedList){.allocation = buffer};
    return OK;
}

int rt_push_nested_list(State *s, PackedList *list, PackedList *source) {
    if (reserve_unique_packed(s, list, 1, sizeof(NestedCell))) return ERROR;
    nested_cells(*list)[list->length++] = (NestedCell){source->allocation, source->length};
    *source = (PackedList){0};
    return OK;
}
