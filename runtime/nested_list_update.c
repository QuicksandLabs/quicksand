#include "nested_list_api.h"
#include "scalar_cell.h"
#include "nested_list_cells.h"

/* The outer home is statically unique; mutation of a child is
 * selected only while no child loan from that home is live. The
 * path packet contains scalar operands, never a managed descriptor.
 * Validate every index before touching the selected child. */
static inline __attribute__((always_inline)) NestedCell *nested_scalar_child(
        PackedList *list, uint64_t index, uint64_t flags) {
    uint32_t position;
    if (!scalar_mutation_index((uint32_t)list->length, index,
                               (flags >> 40) & 1, false, &position)) return NULL;
    return nested_cells(*list) + position;
}

static inline __attribute__((always_inline)) unsigned char *nested_scalar_address(
        PackedList *list, const uint64_t *args, uint64_t flags) {
    NestedCell *cell = nested_scalar_child(list, args[0], flags);
    uint32_t position;
    if (!cell || !scalar_mutation_index((uint32_t)cell->length, args[2],
                                        flags & RELATIVE, false, &position)) return NULL;
    Type item = element(instruction_type(flags));
    return cell->allocation->data + (size_t)position * element_bytes(item);
}

int rt_set_nested_scalar(State *s, PackedList *list, const uint64_t *args, uint64_t flags) {
    unsigned char *address = nested_scalar_address(list, args, flags);
    if (!address) return failure(s, P_INDEX);
    store_scalar_cell(address, args[1], element(instruction_type(flags)));
    return OK;
}

int rt_stream_nested_scalar(State *s, PackedList *list, const uint64_t *args, uint64_t flags) {
    unsigned char *address = nested_scalar_address(list, args, flags);
    if (!address) return failure(s, P_INDEX);
    Type type = instruction_type(flags), item = element(type);
    if (!stream_type(type)) return failure(s, P_CAST);
    uint64_t value = args[1];
    if (element_bytes(item) == 8) {
        __asm__ volatile("movnti %1, (%0)\n\tsfence" : : "r"(address), "r"(value) : "memory");
    } else {
        uint32_t bits = (uint32_t)value;
        if (unqualified(item) == F32) {
            float scalar = (float)real_bits(value);
            __builtin_memcpy(&bits, &scalar, sizeof(bits));
        }
        __asm__ volatile("movnti %1, (%0)\n\tsfence" : : "r"(address), "r"(bits) : "memory");
    }
    return OK;
}

int rt_push_nested_scalar(State *s, PackedList *list, const uint64_t *args, uint64_t flags) {
    NestedCell *cell = nested_scalar_child(list, args[0], flags);
    if (!cell) return failure(s, P_INDEX);
    PackedList child = {cell->allocation, cell->length};
    if (rt_push_unique_packed(s, &child, args[1], instruction_type(flags))) return ERROR;
    *cell = (NestedCell){child.allocation, child.length};
    return OK;
}

/* Self-extension is selected by the compiler from equal index origins.
 * The source and destination are the same local owner so a relocating
 * reserve updates both before the appended copy reads the old prefix. */
int rt_extend_nested_scalar_self(State *s, PackedList *list, uint64_t index, uint64_t flags) {
    NestedCell *cell = nested_scalar_child(list, index, flags);
    if (!cell) return failure(s, P_INDEX);
    PackedList child = {cell->allocation, cell->length};
    if (rt_extend_unique_packed_list(s, &child, &child, instruction_type(flags))) return ERROR;
    *cell = (NestedCell){child.allocation, child.length};
    return OK;
}

/* The caller has proved the source span is a different child. Growth
 * may relocate the selected destination but cannot invalidate the
 * source. Commit the destination home only after successful reserve. */
int rt_extend_nested_scalar_span(State *s, PackedList *list, const unsigned char *data,
                                 size_t count, uint64_t index, uint64_t flags) {
    NestedCell *cell = nested_scalar_child(list, index, flags);
    if (!cell) return failure(s, P_INDEX);
    PackedList child = {cell->allocation, cell->length};
    if (rt_extend_unique_packed_span(s, &child, data, count, instruction_type(flags))) return ERROR;
    *cell = (NestedCell){child.allocation, child.length};
    return OK;
}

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
