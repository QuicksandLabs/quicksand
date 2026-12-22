#include "runtime.h"
#include "borrowed_layout.h"

int rt_view_text_span(State *s, TextBytes *dst, const unsigned char *data, size_t length, const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = borrowed_text_window(data, (uint32_t)length, bounds[0], bounds[1], bounds[2],
                                          flags, unqualified(flags & 255) == UTF8, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) data += window.first;
    *dst = (TextBytes){(uintptr_t)data, window.length};
    return OK;
}

static int owned_text_window(State *s, PackedSlice *dst, Allocation *owner, uint32_t offset, uint32_t length,
                             const int64_t *bounds, unsigned flags, bool transfer, bool same) {
    const unsigned char *data = owner ? owner->data + offset : NULL;
    SliceWindow window;
    Reason reason = borrowed_text_window(data, length, bounds[0], bounds[1], bounds[2], flags,
                                          unqualified(flags & 255) == UTF8, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) offset = slice_byte_offset(offset, window.first, 1);
    if (!same) {
        if (!transfer) retain_reference(owner);
        rt_drop_slice(dst);
    }
    *dst = (PackedSlice){owner, window.length, offset};
    return OK;
}

int rt_view_text_owned_whole(State *s, PackedSlice *dst, unsigned char *header, const int64_t *bounds, unsigned flags) {
    return owned_text_window(s, dst, whole_text_owner(header), TEXT_PREFIX, (uint32_t)whole_text_length(header),
                             bounds, flags, false, false);
}

int rt_move_view_text_owned_whole(State *s, PackedSlice *dst, unsigned char **src, const int64_t *bounds, unsigned flags) {
    int status = owned_text_window(s, dst, whole_text_owner(*src), TEXT_PREFIX, (uint32_t)whole_text_length(*src),
                                   bounds, flags, true, false);
    if (status == OK) *src = NULL;
    return status;
}

int rt_view_text_owned_slice(State *s, PackedSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags) {
    return owned_text_window(s, dst, src->allocation, src->offset, src->length, bounds, flags, false, dst == src);
}

int rt_move_view_text_owned_slice(State *s, PackedSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags) {
    if (dst == src) return rt_view_text_owned_slice(s, dst, src, bounds, flags);
    int status = owned_text_window(s, dst, src->allocation, src->offset, src->length, bounds, flags, true, false);
    if (status == OK) *src = (PackedSlice){0};
    return status;
}

static inline __attribute__((always_inline)) int join_text_spans(State *s, unsigned char **dst,
                                                                const TextBytes *parts, unsigned count, bool grow) {
    size_t start = grow ? whole_text_length(*dst) : 0, length = start;
    for (unsigned j = 0; j < count; ++j)
        if (!checked_text_length(length, parts[j].length, &length)) return failure(s, E_MEMORY);
    uintptr_t old = grow ? (uintptr_t)whole_text_chars(*dst) : 0;
    unsigned char *header;
    if (grow) {
        if (length == start) return OK;
        if (!reserve_whole_text(s, dst, length, MAX_LENGTH)) return failure(s, E_MEMORY);
        header = *dst;
    } else {
        Allocation *fresh = acquire(s, TEXT_PREFIX + length + 1);
        if (!fresh) return failure(s, E_MEMORY);
        header = fresh->data;
    }
    unsigned char *out = header + TEXT_PREFIX + start;
    for (unsigned j = 0; j < count; ++j) {
        uintptr_t address = parts[j].address;
        size_t n = parts[j].length;
        size_t offset;
        if (grow && checked_text_alias_offset(old, start, address, n, &offset))
            address = (uintptr_t)(header + TEXT_PREFIX + offset);
        if (n) move_bytes(out, (const unsigned char *)address, n);
        out += n;
    }
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    header[TEXT_PREFIX + length] = 0;
    if (!grow) {
        release_whole_text(*dst);
        *dst = header;
    }
    return OK;
}

int rt_concat_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count) {
    return join_text_spans(s, dst, parts, count, false);
}

int rt_extend_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count) {
    return join_text_spans(s, dst, parts, count, true);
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
    return (TextSpan){data, (int64_t)length, 1};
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
    return (uint64_t)span_occurrences(byte_span(text, length), &pattern); \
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
