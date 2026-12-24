#include "runtime.h"
#include "borrowed_layout.h"

int rt_view_text_span(State *s, TextBytes *dst, const unsigned char *data, size_t length, const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = borrowed_text_window(data, (uint32_t)length, bounds[0], bounds[1],
                                          flags, unqualified(flags & 255) == UTF8, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) data += window.first;
    *dst = (TextBytes){(uintptr_t)data, window.length};
    return OK;
}

int rt_view_text_span16(State *s, TextBytes *dst, const unsigned char *data, size_t length,
                        const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = borrowed_wide_window(data, (uint32_t)length, bounds[0], bounds[1], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) data += (size_t)window.first * 2;
    *dst = (TextBytes){(uintptr_t)data, window.length};
    return OK;
}

static uint64_t compare_text_span(const unsigned char *a, size_t first, const unsigned char *b,
                                  size_t second, unsigned info, CompareBytes compare) {
    size_t common = first < second ? first : second;
    int order = common ? compare(a, b, common) : 0;
    if (!order) order = (first > second) - (first < second);
    return relation((info >> 8) & 255, order);
}

static uint64_t affix_text_span(const unsigned char *text, size_t length, const unsigned char *pattern,
                                size_t count, unsigned info, CompareBytes compare) {
    size_t at;
    if (!checked_affix_offset(length, count, (info & 255) == STARTS, &at)) return false;
    return !count || compare(text + at, pattern, count) == 0;
}

#define TEXT_SPAN_PREDICATES(suffix, compare) \
uint64_t rt_compare_text_span##suffix(State *s, const unsigned char *a, size_t first, const unsigned char *b, size_t second, unsigned info) { \
    (void)s; \
    return compare_text_span(a, first, b, second, info, compare); \
} \
uint64_t rt_affix_text_span##suffix(State *s, const unsigned char *a, size_t first, const unsigned char *b, size_t second, unsigned info) { \
    (void)s; \
    return affix_text_span(a, first, b, second, info, compare); \
}

TEXT_SPAN_PREDICATES(, compare_bytes)
TEXT_SPAN_PREDICATES(_target, compare_bytes_target)
TEXT_SPAN_PREDICATES(_auto, select_compare(s))

static inline TextSpan byte_span(const unsigned char *data, size_t length) {
    return (TextSpan){data, (int64_t)length};
}

static ScalarNumber find_text_span(State *s, TextSpan text, TextSpan needle, FindByte find) {
    Pattern pattern = prepare_pattern(needle, find, false);
    int64_t found = find_span(&pattern, text, 0, false);
    if (found < 0) {
        failure(s, R_ABSENT);
        return (ScalarNumber){.reason = R_ABSENT};
    }
    return (ScalarNumber){.bits = (uint64_t)found};
}

#define TEXT_SPAN_SEARCH(suffix, find, count) \
ScalarNumber rt_find_text_span##suffix(State *s, const unsigned char *text, size_t length, const unsigned char *needle, size_t width) { \
    return find_text_span(s, byte_span(text, length), byte_span(needle, width), find); \
} \
uint64_t rt_count_text_span##suffix(State *s, const unsigned char *text, size_t length, const unsigned char *needle, size_t width) { \
    (void)s; \
    if (width == 1) return length ? (count)(text, length, *needle) : 0; \
    Pattern pattern = prepare_pattern(byte_span(needle, width), find, false); \
    return (uint64_t)span_occurrences(byte_span(text, length), &pattern, false); \
} \
uint64_t rt_contains_text_span##suffix(State *s, const unsigned char *needle, size_t width, const unsigned char *text, size_t length, unsigned invert) { \
    (void)s; \
    Pattern pattern = prepare_pattern(byte_span(needle, width), find, false); \
    return (find_span(&pattern, byte_span(text, length), 0, false) >= 0) != ((invert & 1) != 0); \
}

TEXT_SPAN_SEARCH(, find_byte_baseline, count_byte_baseline)
TEXT_SPAN_SEARCH(_target, find_byte_target, count_byte_target)
TEXT_SPAN_SEARCH(_auto, select_find(s), select_count(s))

int rt_print_text_span(State *s, const unsigned char *text, size_t length) {
#ifdef QS_THREADS
    start_output(s);
    return print_result(s, !length || rt_output_zf(1, text, length) > 0);
#else
    return !length || rt_output_zf(1, text, length) > 0 ? OK : failure(s, E_WRITE);
#endif
}

#ifdef QS_THREADS
int rt_thread_print_span_end(State *s, const unsigned char *text, size_t length) {
    start_output(s);
    bool ok = !length || rt_output_zf(1, text, length) > 0;
    s->writing = false;
    stream_unlock(&heap_root(s)->output_lock);
    return ok ? OK : failure(s, E_WRITE);
}
#endif
