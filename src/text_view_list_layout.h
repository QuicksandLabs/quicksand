#ifndef QS_TEXT_VIEW_LIST_LAYOUT_H
#define QS_TEXT_VIEW_LIST_LAYOUT_H

#include "heap_layout.h"

enum { VIEW_LIST_PREFIX = sizeof(uintptr_t), VIEW_LIST_CELL = 2 * sizeof(uintptr_t) };

_Static_assert(sizeof(uintptr_t) == 8, "native 64-bit text view list layout");

static inline size_t borrowed_view_list_payload(size_t count) {
    return count * VIEW_LIST_CELL;
}

static inline size_t view_list_payload(size_t count) {
    return VIEW_LIST_PREFIX + borrowed_view_list_payload(count);
}

static inline size_t view_list_address_offset(size_t index) {
    return ALLOCATION_HEADER + view_list_payload(index);
}

static inline size_t view_part_byte_offset(size_t start, size_t width) {
    return start * width;
}

/* All packed view cells are bounded substrings of a checked text span.
 * Once the separator is bounded, one sum of three <= MAX_LENGTH terms
 * cannot overflow a native size_t. The caller rejects totals > MAX_LENGTH
 * after each step, before computing storage or copying anything. */
static inline size_t view_join_length(size_t previous, size_t part, size_t separator) {
    return previous + part + separator;
}

#endif
