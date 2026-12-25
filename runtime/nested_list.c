#include "nested_list_api.h"
#include "nested_list_cells.h"
#include "slice_layout.h"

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

static inline __attribute__((always_inline)) int clone_nested_range(State *s, PackedList *dst,
        const PackedList *src, size_t first, size_t count, Type child_type) {
    PackedList copy = {0};
    if (rt_new_nested_list(s, &copy, (unsigned)count)) return ERROR;
    for (size_t j = 0; j < count; ++j) {
        NestedCell cell = nested_cells(*src)[first + j];
        PackedList item = {cell.allocation, cell.length}, child = {0};
        if (rt_clone_unique_packed(s, &child, &item, child_type)) {
            release_unique_nested_list(copy);
            return ERROR;
        }
        nested_cells(copy)[copy.length++] = (NestedCell){child.allocation, child.length};
    }
    release_unique_nested_list(*dst);
    *dst = copy;
    return OK;
}

int rt_clone_nested_list(State *s, PackedList *dst, const PackedList *src, Type type) {
    return clone_nested_range(s, dst, src, 0, src->length, element(type));
}

/* Read-only nested slices carry the actual first child cell and
 * count. All child owners remain in the statically live source. */
int rt_borrow_nested_list(State *s, BorrowedSpan *dst, const PackedList *src,
                          const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->allocation ? src->allocation->data : NULL;
    if (window.first) data += (size_t)window.first * sizeof(NestedCell);
    *dst = (BorrowedSpan){data, window.length};
    return OK;
}

int rt_snapshot_nested_list(State *s, PackedList *dst, const PackedList *src, const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    return clone_nested_range(s, dst, src, window.first, window.length, element(instruction_type(flags)));
}
