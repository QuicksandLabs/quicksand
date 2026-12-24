#include "runtime.h"

/* Fixed two-byte code units, chosen by the compiler. The two-way search
   implementation is shared with generic text but never reads a Value. */
static inline TextSpan whole_wide_span(unsigned char *header) {
    return (TextSpan){whole_text_chars(header), (int64_t)whole_text_length(header), 2};
}

uint64_t rt_compare_wide_span(State *s, const unsigned char *left, size_t first,
                              const unsigned char *right, size_t second, unsigned info) {
    (void)s;
    size_t common = first < second ? first : second;
    int order = 0;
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

uint64_t rt_affix_wide_span(State *s, const unsigned char *text, size_t length,
                            const unsigned char *pattern, size_t count, unsigned info) {
    (void)s;
    size_t at;
    if (!checked_affix_offset(length, count, (info & 255) == STARTS, &at)) return false;
    if (!count) return true;
    return compare_bytes(text + 2 * at, pattern, 2 * count) == 0;
}

static inline ScalarNumber find_wide_span(State *s, TextSpan text, TextSpan needle) {
    Pattern pattern = prepare_pattern(needle, NULL, true);
    int64_t found = find_span(&pattern, text, 0, true);
    if (found < 0) {
        failure(s, R_ABSENT);
        return (ScalarNumber){.reason = R_ABSENT};
    }
    return (ScalarNumber){.bits = (uint64_t)found};
}

static inline uint64_t count_wide_span(TextSpan text, TextSpan needle) {
    if (needle.length == 1)
        return count_unit16(text.base, (size_t)text.length, read_unit16(needle.base));
    Pattern pattern = prepare_pattern(needle, NULL, true);
    return (uint64_t)span_occurrences(text, &pattern);
}

static inline uint64_t contains_wide_span(TextSpan needle, TextSpan text, unsigned invert) {
    Pattern pattern = prepare_pattern(needle, NULL, true);
    return (find_span(&pattern, text, 0, true) >= 0) != ((invert & 1) != 0);
}

uint64_t rt_compare_whole16(State *s, unsigned char *a, unsigned char *b, unsigned info) {
    return rt_compare_wide_span(s, whole_text_chars(a), whole_text_length(a),
                                whole_text_chars(b), whole_text_length(b), info);
}

uint64_t rt_affix_whole16(State *s, unsigned char *text, unsigned char *pattern, unsigned info) {
    return rt_affix_wide_span(s, whole_text_chars(text), whole_text_length(text),
                              whole_text_chars(pattern), whole_text_length(pattern), info);
}

ScalarNumber rt_find_whole16(State *s, unsigned char *text, unsigned char *needle) {
    return find_wide_span(s, whole_wide_span(text), whole_wide_span(needle));
}

uint64_t rt_count_whole16(State *s, unsigned char *text, unsigned char *needle) {
    (void)s;
    return count_wide_span(whole_wide_span(text), whole_wide_span(needle));
}

uint64_t rt_contains_whole16(State *s, unsigned char *needle, unsigned char *text, unsigned invert) {
    (void)s;
    return contains_wide_span(whole_wide_span(needle), whole_wide_span(text), invert);
}

ScalarNumber rt_find_wide_span(State *s, const unsigned char *text, size_t n, const unsigned char *needle, size_t m) {
    return find_wide_span(s, (TextSpan){text, (int64_t)n, 2}, (TextSpan){needle, (int64_t)m, 2});
}

uint64_t rt_count_wide_span(State *s, const unsigned char *text, size_t n, const unsigned char *needle, size_t m) {
    (void)s;
    return count_wide_span((TextSpan){text, (int64_t)n, 2}, (TextSpan){needle, (int64_t)m, 2});
}

uint64_t rt_contains_wide_span(State *s, const unsigned char *needle, size_t m,
                              const unsigned char *text, size_t n, unsigned invert) {
    (void)s;
    return contains_wide_span((TextSpan){needle, (int64_t)m, 2}, (TextSpan){text, (int64_t)n, 2}, invert);
}
