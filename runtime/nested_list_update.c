#include "nested_list_api.h"
#include "scalar_cell.h"
#include "nested_list_cells.h"

int rt_set_nested_list(State *s, PackedList *list, PackedList *source, uint64_t index, unsigned flags) {
    uint32_t position;
    if (!scalar_mutation_index((uint32_t)list->length, index, flags & RELATIVE, false, &position))
        return failure(s, P_INDEX);
    NestedCell *cell = nested_cells(*list) + position;
    release_unique_packed((PackedList){.allocation = cell->allocation});
    *cell = (NestedCell){source->allocation, source->length};
    *source = (PackedList){0};
    return OK;
}

int rt_insert_nested_list(State *s, PackedList *list, PackedList *source, uint64_t index, unsigned flags) {
    uint32_t position;
    if (!scalar_mutation_index((uint32_t)list->length, index, flags & RELATIVE, true, &position))
        return failure(s, P_INDEX);
    if (reserve_unique_packed(s, list, 1, sizeof(NestedCell))) return ERROR;
    NestedCell *cells = nested_cells(*list);
    for (size_t j = list->length; j > position; --j) cells[j] = cells[j - 1];
    cells[position] = (NestedCell){source->allocation, source->length};
    ++list->length;
    *source = (PackedList){0};
    return OK;
}

static inline __attribute__((always_inline)) int take_nested_list(State *s, PackedList *list,
        PackedList *dst, uint64_t index, unsigned flags, bool pop) {
    uint32_t position;
    if (pop) {
        if (!list->length) return failure(s, P_INDEX);
        position = (uint32_t)list->length - 1;
    } else if (!scalar_mutation_index((uint32_t)list->length, index, flags & RELATIVE, false, &position))
        return failure(s, P_INDEX);
    NestedCell *cells = nested_cells(*list);
    NestedCell taken = cells[position];
    --list->length;
    if (!pop) for (size_t j = position; j < list->length; ++j) cells[j] = cells[j + 1];
    release_unique_packed(*dst);
    *dst = (PackedList){taken.allocation, taken.length};
    return OK;
}

int rt_pop_nested_list(State *s, PackedList *list, PackedList *dst) {
    return take_nested_list(s, list, dst, 0, 0, true);
}

int rt_remove_nested_list(State *s, PackedList *list, PackedList *dst, uint64_t index, unsigned flags) {
    return take_nested_list(s, list, dst, index, flags, false);
}

int rt_reverse_nested_list(State *s, PackedList *list) {
    (void)s;
    if (list->length < 2) return OK;
    NestedCell *cells = nested_cells(*list);
    for (size_t j = 0; j < list->length / 2; ++j) {
        size_t k = list->length - 1 - j;
        NestedCell item = cells[j];
        cells[j] = cells[k];
        cells[k] = item;
    }
    return OK;
}
