#include "header_list_api.h"
#include "header_list_cells.h"
#include "order_cells.h"

static bool less_byte_header(const unsigned char *a, const unsigned char *b) {
    size_t x = whole_text_length(a), y = whole_text_length(b);
    size_t common = x < y ? x : y;
    int order = common ? compare_bytes(a + TEXT_PREFIX, b + TEXT_PREFIX, common) : 0;
    return order ? order < 0 : x < y;
}

static bool less_wide_header(const unsigned char *a, const unsigned char *b) {
    size_t x = whole_text_length(a), y = whole_text_length(b);
    size_t common = x < y ? x : y;
    for (size_t j = 0; j < common; ++j) {
        uint16_t left = read_unit16(a + TEXT_PREFIX + 2 * j);
        uint16_t right = read_unit16(b + TEXT_PREFIX + 2 * j);
        if (left != right) return left < right;
    }
    return x < y;
}

ORDER(byte_header, HeaderCell, less_byte_header)
ORDER(wide_header, HeaderCell, less_wide_header)

int rt_sort_header_list(State *s, PackedList *list) {
    (void)s;
    if (list->length > 1) byte_header_sort(header_cells(*list), list->length, depth_limit(list->length));
    return OK;
}

int rt_sort_header_list16(State *s, PackedList *list) {
    (void)s;
    if (list->length > 1) wide_header_sort(header_cells(*list), list->length, depth_limit(list->length));
    return OK;
}
