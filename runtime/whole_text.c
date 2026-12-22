#include "runtime.h"

int rt_join_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned info) {
    bool grow = info & GROW_TEXT;
    unsigned count = info & TEXT_PARTS;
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
        if (checked_text_alias_offset(old, start, address, n, &offset))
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

int rt_join_whole(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info) {
    bool grow = info & GROW_TEXT;
    unsigned count = info & TEXT_PARTS;
    size_t start = grow ? whole_text_length(*dst) : 0, length = start;
    for (unsigned j = 0; j < count; ++j)
        if (!checked_text_length(length, whole_text_length(parts[j]), &length)) return failure(s, E_MEMORY);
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
        size_t n = whole_text_length(parts[j]);
        move_bytes(out, whole_text_chars(parts[j]), n);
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

int rt_concat_whole(State *s, unsigned char **dst, unsigned char *a, unsigned char *b) {
    size_t first = whole_text_length(a), second = whole_text_length(b);
    size_t length;
    if (!checked_text_length(first, second, &length)) return failure(s, E_MEMORY);
    Allocation *fresh = acquire(s, TEXT_PREFIX + length + 1);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *header = fresh->data;
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    move_bytes(header + TEXT_PREFIX, whole_text_chars(a), first);
    move_bytes(header + TEXT_PREFIX + first, whole_text_chars(b), second);
    header[TEXT_PREFIX + length] = 0;
    release_whole_text(*dst);
    *dst = header;
    return OK;
}

int rt_extend_whole(State *s, unsigned char **dst, unsigned char *suffix) {
    size_t added = whole_text_length(suffix), previous = whole_text_length(*dst);
    if (!added) return OK;
    size_t length;
    if (!checked_text_length(previous, added, &length)) return failure(s, E_MEMORY);
    bool alias = suffix == *dst;
    if (!reserve_whole_text(s, dst, length, MAX_LENGTH)) return failure(s, E_MEMORY);
    if (alias) suffix = *dst;
    unsigned char *header = *dst;
    move_bytes(header + TEXT_PREFIX + previous, whole_text_chars(suffix), added);
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    header[TEXT_PREFIX + length] = 0;
    return OK;
}

static uint64_t compare_whole(unsigned char *a, unsigned char *b, unsigned info, CompareBytes compare) {
    size_t first = whole_text_length(a), second = whole_text_length(b);
    size_t common = first < second ? first : second;
    int order = common ? compare(whole_text_chars(a), whole_text_chars(b), common) : 0;
    if (!order) order = (first > second) - (first < second);
    return relation((info >> 8) & 255, order);
}

uint64_t rt_compare_whole(State *s, unsigned char *a, unsigned char *b, unsigned info) {
    (void)s;
    return compare_whole(a, b, info, compare_bytes);
}

uint64_t rt_compare_whole_target(State *s, unsigned char *a, unsigned char *b, unsigned info) {
    (void)s;
    return compare_whole(a, b, info, compare_bytes_target);
}

uint64_t rt_compare_whole_auto(State *s, unsigned char *a, unsigned char *b, unsigned info) {
    return compare_whole(a, b, info, select_compare(s));
}

static uint64_t affix_whole(unsigned char *text, unsigned char *pattern, unsigned info, CompareBytes compare) {
    size_t length = whole_text_length(text), count = whole_text_length(pattern);
    size_t at;
    if (!checked_affix_offset(length, count, (info & 255) == STARTS, &at)) return false;
    if (!count) return true;
    return compare(whole_text_chars(text) + at, whole_text_chars(pattern), count) == 0;
}

uint64_t rt_affix_whole(State *s, unsigned char *text, unsigned char *pattern, unsigned info) {
    (void)s;
    return affix_whole(text, pattern, info, compare_bytes);
}

uint64_t rt_affix_whole_target(State *s, unsigned char *text, unsigned char *pattern, unsigned info) {
    (void)s;
    return affix_whole(text, pattern, info, compare_bytes_target);
}

uint64_t rt_affix_whole_auto(State *s, unsigned char *text, unsigned char *pattern, unsigned info) {
    return affix_whole(text, pattern, info, select_compare(s));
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
