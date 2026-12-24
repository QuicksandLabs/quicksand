#include "header_list_api.h"
#include "scalar_cell.h"
#include "header_list_cells.h"

static inline __attribute__((always_inline)) int take_header(State *s, PackedList *list, unsigned char **dst,
        uint64_t index, unsigned flags, bool pop, bool unique) {
    uint32_t position;
    if (pop) {
        if (!list->length) return failure(s, P_INDEX);
        position = (uint32_t)list->length - 1;
    } else if (!scalar_mutation_index((uint32_t)list->length, index, flags & RELATIVE, false, &position))
        return failure(s, P_INDEX);
    HeaderCell *cells = header_cells(*list);
    unsigned char *header = cells[position];
    --list->length;
    if (!pop && position < list->length)
        move_bytes(cells + position, cells + position + 1, (list->length - position) * sizeof(*cells));
    if (unique) release_unique_whole_text(*dst);
    *dst = header;
    return OK;
}

int rt_remove_header_list(State *s, PackedList *list, unsigned char **dst, uint64_t index, unsigned flags) {
    return take_header(s, list, dst, index, flags, false, true);
}

int rt_remove_static_header_list(State *s, PackedList *list, unsigned char **dst, uint64_t index, unsigned flags) {
    return take_header(s, list, dst, index, flags, false, false);
}

int rt_pop_header_list(State *s, PackedList *list, unsigned char **dst) {
    return take_header(s, list, dst, 0, 0, true, true);
}

int rt_pop_static_header_list(State *s, PackedList *list, unsigned char **dst) {
    return take_header(s, list, dst, 0, 0, true, false);
}
