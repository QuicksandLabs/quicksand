#include "runtime.h"

/* Fixed two-byte code units, chosen by the compiler. The two-way search
   implementation is shared with generic text but never reads a Value. */
static inline TextSpan wide_span(unsigned char *header) {
    return (TextSpan){whole_text_chars(header), (int64_t)whole_text_length(header), 2};
}

uint64_t rt_compare_whole16(State *s, unsigned char *a, unsigned char *b, unsigned info) {
    (void)s;
    size_t first = whole_text_length(a), second = whole_text_length(b);
    size_t common = first < second ? first : second;
    int order = 0;
    const unsigned char *left = whole_text_chars(a), *right = whole_text_chars(b);
    for (size_t j = 0; j < common; ++j) {
        unsigned x = read_unit16(left + j * 2), y = read_unit16(right + j * 2);
        if (x != y) {
            order = x < y ? -1 : 1;
            break;
        }
    }
    if (!order) order = (first > second) - (first < second);
    return relation((info >> 8) & 255, order);
}

uint64_t rt_affix_whole16(State *s, unsigned char *text, unsigned char *pattern, unsigned info) {
    (void)s;
    size_t length = whole_text_length(text), count = whole_text_length(pattern);
    size_t at;
    if (!checked_affix_offset(length, count, (info & 255) == STARTS, &at)) return false;
    if (!count) return true;
    return compare_bytes(whole_text_chars(text) + 2 * at, whole_text_chars(pattern), 2 * count) == 0;
}

ScalarNumber rt_find_whole16(State *s, unsigned char *text, unsigned char *needle) {
    Pattern pattern = prepare_pattern(wide_span(needle), NULL, true);
    int64_t found = find_span(&pattern, wide_span(text), 0, true);
    if (found < 0) {
        failure(s, R_ABSENT);
        return (ScalarNumber){.reason = R_ABSENT};
    }
    return (ScalarNumber){.bits = (uint64_t)found};
}

uint64_t rt_count_whole16(State *s, unsigned char *text, unsigned char *needle) {
    (void)s;
    Pattern pattern = prepare_pattern(wide_span(needle), NULL, true);
    return (uint64_t)span_occurrences(wide_span(text), &pattern);
}

uint64_t rt_contains_whole16(State *s, unsigned char *needle, unsigned char *text, unsigned invert) {
    (void)s;
    Pattern pattern = prepare_pattern(wide_span(needle), NULL, true);
    return (find_span(&pattern, wide_span(text), 0, true) >= 0) != ((invert & 1) != 0);
}
