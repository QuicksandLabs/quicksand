#include "header_list_api.h"
#include "header_list_cells.h"

static inline __attribute__((always_inline)) bool equal_header(unsigned char *header,
        const unsigned char *query, size_t length, size_t width) {
    return whole_text_length(header) == length &&
           (!length || !compare_bytes(whole_text_chars(header), query, length * width));
}

static inline __attribute__((always_inline)) int64_t header_find(const PackedList *list,
        const unsigned char *query, size_t length, size_t width) {
    for (size_t j = 0; j < list->length; ++j)
        if (equal_header(header_cell(*list, j), query, length, width)) return (int64_t)j;
    return -1;
}

#define HEADER_SEARCH(suffix, width) \
ScalarNumber rt_find_header_list_span##suffix(State *s, const PackedList *list, \
                                             const unsigned char *query, size_t length) { \
    int64_t found = header_find(list, query, length, width); \
    if (found < 0) { \
        failure(s, R_ABSENT); \
        return (ScalarNumber){.reason = R_ABSENT}; \
    } \
    return (ScalarNumber){.bits = (uint64_t)found}; \
} \
uint64_t rt_count_header_list_span##suffix(State *s, const PackedList *list, \
                                         const unsigned char *query, size_t length) { \
    (void)s; \
    uint64_t count = 0; \
    for (size_t j = 0; j < list->length; ++j) \
        count += equal_header(header_cell(*list, j), query, length, width); \
    return count; \
} \
uint64_t rt_contains_header_list_span##suffix(State *s, const PackedList *list, \
                                            const unsigned char *query, size_t length, unsigned info) { \
    (void)s; \
    return (header_find(list, query, length, width) >= 0) != !!(info & (1u << 16)); \
}

HEADER_SEARCH(, 1)
HEADER_SEARCH(16, 2)
