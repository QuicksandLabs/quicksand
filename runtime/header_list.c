#include "header_list_api.h"
#include "text_join_copy.h"
#include "scalar_cell.h"

/* A homogeneous owning text list has one pointer to the existing text
 * header per element. The compiler transfers freshly owned elements here;
 * null denotes the normal empty owning string. The cell has no value
 * descriptor, length, width or ownership tag. No element is shared. */
#include "header_list_cells.h"

void release_unique_header_list(PackedList list) {
    for (size_t j = 0; j < list.length; ++j)
        release_unique_whole_text(header_cell(list, j));
    release_unique_packed(list);
}

void rt_drop_header_list(PackedList *list) {
    release_unique_header_list(*list);
    *list = (PackedList){0};
}

void rt_move_header_list(PackedList *dst, PackedList *src) {
    if (dst == src) return;
    release_unique_header_list(*dst);
    *dst = *src;
    *src = (PackedList){0};
}

void rt_release_header_list_frame(const void *slots, size_t count) {
    const PackedList *lists = slots;
    for (size_t j = 0; j < count; ++j) release_unique_header_list(lists[j]);
}

static inline __attribute__((always_inline)) int new_header_list(State *s, PackedList *dst, unsigned capacity, bool static_cells) {
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *array = capacity ? acquire_unique(s, capacity * sizeof(unsigned char *)) : NULL;
    if (capacity && !array) return failure(s, E_MEMORY);
    if (static_cells) release_unique_packed(*dst);
    else release_unique_header_list(*dst);
    *dst = (PackedList){.allocation = array};
    return OK;
}

int rt_new_header_list(State *s, PackedList *dst, unsigned capacity) {
    return new_header_list(s, dst, capacity, false);
}

int rt_new_static_header_list(State *s, PackedList *dst, unsigned capacity) {
    return new_header_list(s, dst, capacity, true);
}

int rt_clone_header_list(State *s, PackedList *dst, const PackedList *src, unsigned width) {
    PackedList copy = {0};
    if (rt_new_header_list(s, &copy, (unsigned)src->length)) return ERROR;
    for (size_t j = 0; j < src->length; ++j) {
        unsigned char *header = header_cell(*src, j), *fresh = NULL;
        if (header) {
            size_t bytes;
            if (!checked_text_storage(whole_text_length(header), width, &bytes)) {
                release_unique_header_list(copy);
                return failure(s, E_MEMORY);
            }
            Allocation *owner = acquire_unique(s, bytes);
            if (!owner) {
                release_unique_header_list(copy);
                return failure(s, E_MEMORY);
            }
            fresh = owner->data;
            copy_join_piece(fresh, header, bytes);
        }
        header_cells(copy)[copy.length++] = fresh;
    }
    release_unique_header_list(*dst);
    *dst = copy;
    return OK;
}

int rt_push_static_header_list(State *s, PackedList *dst, unsigned char *source) {
    if (reserve_unique_packed(s, dst, 1, sizeof(source))) return ERROR;
    header_cells(*dst)[dst->length] = source;
    ++dst->length;
    return OK;
}

int rt_push_header_list(State *s, PackedList *dst, unsigned char **source) {
    if (reserve_unique_packed(s, dst, 1, sizeof(*source))) return ERROR;
    header_cells(*dst)[dst->length] = *source;
    ++dst->length;
    *source = NULL;
    return OK;
}

int rt_set_header_list(State *s, PackedList *dst, unsigned char **source, uint64_t index, unsigned flags) {
    uint32_t position;
    if (!scalar_mutation_index((uint32_t)dst->length, index, flags & RELATIVE, false, &position))
        return failure(s, P_INDEX);
    HeaderCell *cell = header_cells(*dst) + position;
    release_unique_whole_text(*cell);
    *cell = *source;
    *source = NULL;
    return OK;
}

static inline __attribute__((always_inline)) int join_headers(State *s, unsigned char **dst,
       const PackedList *list, const unsigned char *separator, size_t separator_length, size_t width, bool unique) {
    size_t length = 0;
    for (size_t j = 0; j < list->length; ++j) {
        if (j && !checked_text_length(length, separator_length, &length)) return failure(s, E_MEMORY);
        if (!checked_text_length(length, whole_text_length(header_cell(*list, j)), &length))
            return failure(s, E_MEMORY);
    }
    size_t bytes;
    if (!checked_text_storage(length, width, &bytes)) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, bytes) : acquire(s, bytes);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data, *p = whole_text_chars(out);
    for (size_t j = 0; j < list->length; ++j) {
        if (j && separator_length) {
            copy_join_piece(p, separator, separator_length * width);
            p += separator_length * width;
        }
        unsigned char *header = header_cell(*list, j);
        size_t n = whole_text_length(header) * width;
        if (n) copy_join_piece(p, whole_text_chars(header), n);
        p += n;
    }
    __builtin_memcpy(out, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(p, 0);
    else *p = 0;
    release_whole_text_selected(*dst, unique);
    *dst = out;
    return OK;
}

#define HEADER_JOIN(name, width, unique) \
int name(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length) { \
    return join_headers(s, dst, list, separator, length, width, unique); \
}
HEADER_JOIN(rt_join_header_list, 1, false)
HEADER_JOIN(rt_join_header_list16, 2, false)
HEADER_JOIN(rt_join_unique_header_list, 1, true)
HEADER_JOIN(rt_join_unique_header_list16, 2, true)
