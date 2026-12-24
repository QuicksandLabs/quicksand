#include "header_list_api.h"
#include "scalar_cell.h"
#include "header_list_cells.h"

static inline __attribute__((always_inline)) int insert_header(State *s, PackedList *list,
        unsigned char *header, uint64_t index, unsigned flags) {
    uint32_t position;
    if (!scalar_mutation_index((uint32_t)list->length, index, flags & RELATIVE, true, &position))
        return failure(s, P_INDEX);
    if (reserve_unique_packed(s, list, 1, sizeof(HeaderCell))) return ERROR;
    HeaderCell *cells = header_cells(*list);
    for (size_t j = list->length; j > position; --j) cells[j] = cells[j - 1];
    cells[position] = header;
    ++list->length;
    return OK;
}

int rt_insert_static_header_list(State *s, PackedList *list, unsigned char *header, uint64_t index, unsigned flags) {
    return insert_header(s, list, header, index, flags);
}

int rt_insert_header_list(State *s, PackedList *list, unsigned char **source, uint64_t index, unsigned flags) {
    int result = insert_header(s, list, *source, index, flags);
    if (!result) *source = NULL;
    return result;
}
