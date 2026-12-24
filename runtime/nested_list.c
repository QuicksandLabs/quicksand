#include "nested_list_api.h"
#include "nested_list_cells.h"

void release_unique_nested_list(PackedList list) {
    for (size_t j = 0; j < list.length; ++j)
        release_unique_packed((PackedList){.allocation = nested_cells(list)[j].allocation});
    release_unique_packed(list);
}

void rt_drop_nested_list(PackedList *list) {
    release_unique_nested_list(*list);
    *list = (PackedList){0};
}

void rt_move_nested_list(PackedList *dst, PackedList *src) {
    if (dst == src) return;
    release_unique_nested_list(*dst);
    *dst = *src;
    *src = (PackedList){0};
}

void rt_release_nested_list_frame(const void *slots, size_t count) {
    const PackedList *lists = slots;
    for (size_t j = 0; j < count; ++j) release_unique_nested_list(lists[j]);
}

int rt_new_nested_list(State *s, PackedList *dst, unsigned capacity) {
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *buffer = capacity ? acquire_unique(s, capacity * sizeof(NestedCell)) : NULL;
    if (capacity && !buffer) return failure(s, E_MEMORY);
    release_unique_nested_list(*dst);
    *dst = (PackedList){.allocation = buffer};
    return OK;
}

int rt_push_nested_list(State *s, PackedList *list, PackedList *source) {
    if (reserve_unique_packed(s, list, 1, sizeof(NestedCell))) return ERROR;
    nested_cells(*list)[list->length++] = (NestedCell){source->allocation, source->length};
    *source = (PackedList){0};
    return OK;
}

int rt_clone_nested_list(State *s, PackedList *dst, const PackedList *src, Type type) {
    PackedList copy = {0};
    if (rt_new_nested_list(s, &copy, (unsigned)src->length)) return ERROR;
    for (size_t j = 0; j < src->length; ++j) {
        NestedCell cell = nested_cells(*src)[j];
        PackedList item = {cell.allocation, cell.length}, child = {0};
        if (rt_clone_unique_packed(s, &child, &item, element(type))) {
            release_unique_nested_list(copy);
            return ERROR;
        }
        nested_cells(copy)[copy.length++] = (NestedCell){child.allocation, child.length};
    }
    release_unique_nested_list(*dst);
    *dst = copy;
    return OK;
}
