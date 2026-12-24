#include "runtime.h"
#include "text_replace_layout.h"

static inline TextSpan replacement_span(TextBytes text, unsigned width) {
    return (TextSpan){(const unsigned char *)text.address, (int64_t)text.length, width};
}

static inline TextBytes replacement_whole(unsigned char *header) {
    return (TextBytes){(uintptr_t)whole_text_chars(header), whole_text_length(header)};
}

/* The generated call carries typed spans, or three whole-text headers.
   Width is selected by the compiler, not stored alongside the string. */
static inline __attribute__((always_inline)) int replace_native(State *s, unsigned char **dst,
        TextBytes source, TextBytes query, TextBytes replacement, unsigned width, FindByte search, bool unique) {
    if (!query.length) return failure(s, E_SEPARATOR);
    if (source.length > MAX_LENGTH || query.length > MAX_LENGTH || replacement.length > MAX_LENGTH)
        return failure(s, E_MEMORY);
    TextSpan haystack = replacement_span(source, width);
    Pattern pattern = prepare_pattern(replacement_span(query, width), search, width == 2);
    size_t count = query.length != replacement.length ? (size_t)span_occurrences(haystack, &pattern) : 0;
    size_t length;
    if (!checked_replaced_length(source.length, query.length, replacement.length, count, &length))
        return failure(s, E_MEMORY);
    size_t bytes = TEXT_PREFIX + (length + 1) * width;
    Allocation *fresh = unique ? acquire_unique(s, bytes) : acquire(s, bytes);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    size_t start = 0, produced = 0;
    int64_t at;
    while ((at = find_span(&pattern, haystack, (int64_t)start, width == 2)) >= 0) {
        size_t gap = (size_t)at - start;
        if (gap) move_bytes(out + produced * width, haystack.base + start * width, gap * width);
        produced += gap;
        if (replacement.length) move_bytes(out + produced * width, (const unsigned char *)replacement.address,
                                           replacement.length * width);
        produced += replacement.length;
        start = (size_t)at + query.length;
    }
    size_t remaining = source.length - start;
    if (remaining) move_bytes(out + produced * width, haystack.base + start * width, remaining * width);
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(out + length * 2, 0);
    else out[length] = 0;
    release_whole_text_selected(*dst, unique);
    *dst = fresh->data;
    return OK;
}

#define NATIVE_REPLACE(prefix, suffix, width, search, unique) \
int rt_##prefix##replace_whole##suffix(State *s, unsigned char **dst, unsigned char *text, \
                             unsigned char *query, unsigned char *replacement) { \
    return replace_native(s, dst, replacement_whole(text), replacement_whole(query), \
                          replacement_whole(replacement), width, search, unique); \
} \
int rt_##prefix##replace_spans##suffix(State *s, unsigned char **dst, const TextBytes *parts) { \
    return replace_native(s, dst, parts[0], parts[1], parts[2], width, search, unique); \
}

NATIVE_REPLACE(, , 1, find_byte_baseline, false)
NATIVE_REPLACE(, _target, 1, find_byte_target, false)
NATIVE_REPLACE(, _auto, 1, select_find(s), false)
NATIVE_REPLACE(, 16, 2, NULL, false)
NATIVE_REPLACE(unique_, , 1, find_byte_baseline, true)
NATIVE_REPLACE(unique_, _target, 1, find_byte_target, true)
NATIVE_REPLACE(unique_, _auto, 1, select_find(s), true)
NATIVE_REPLACE(unique_, 16, 2, NULL, true)
