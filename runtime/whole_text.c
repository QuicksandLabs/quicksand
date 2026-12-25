#include "runtime.h"

static inline __attribute__((always_inline)) int join_whole_selected(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info, bool unique, uint64_t self_parts) {
    bool grow = info & GROW_TEXT;
    unsigned count = info & TEXT_PARTS;
    size_t start = grow ? whole_text_length(*dst) : 0, length = start;
    for (unsigned j = 0; j < count; ++j)
        if (!checked_text_length(length, whole_text_length(parts[j]), &length)) return failure(s, E_MEMORY);
    unsigned char *header;
    if (grow) {
        if (length == start) return OK;
        if (!(unique ? reserve_unique_whole_text(s, dst, length, MAX_LENGTH) :
                        reserve_whole_text(s, dst, length, MAX_LENGTH))) return failure(s, E_MEMORY);
        header = *dst;
    } else {
        Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + length + 1) : acquire(s, TEXT_PREFIX + length + 1);
        if (!fresh) return failure(s, E_MEMORY);
        header = fresh->data;
    }
    unsigned char *out = header + TEXT_PREFIX + start;
    for (unsigned j = 0; j < count; ++j) {
        unsigned char *part = (self_parts & 1) ? header : parts[j];
        self_parts >>= 1;
        size_t n = whole_text_length(part);
        move_bytes(out, whole_text_chars(part), n);
        out += n;
    }
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    header[TEXT_PREFIX + length] = 0;
    if (!grow) {
        release_whole_text_selected(*dst, unique);
        *dst = header;
    }
    return OK;
}

int rt_join_whole(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info) {
    return join_whole_selected(s, dst, parts, info, false, 0);
}

int rt_unique_join_whole(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info) {
    return join_whole_selected(s, dst, parts, info, true, 0);
}

/* self_parts is an immediate compile-time alias map, not per-value
 * ownership state. Each marked whole-header input denotes the original
 * prefix, which may relocate while reserving the final unique result. */
int rt_unique_extend_self_parts(State *s, unsigned char **dst, unsigned char *const *parts,
                                unsigned count, uint64_t self_parts) {
    return join_whole_selected(s, dst, parts, count | GROW_TEXT, true, self_parts);
}

static inline __attribute__((always_inline)) int concat_whole_selected(State *s, unsigned char **dst, unsigned char *a, unsigned char *b, bool unique) {
    size_t first = whole_text_length(a), second = whole_text_length(b);
    size_t length;
    if (!checked_text_length(first, second, &length)) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + length + 1) : acquire(s, TEXT_PREFIX + length + 1);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *header = fresh->data;
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    move_bytes(header + TEXT_PREFIX, whole_text_chars(a), first);
    move_bytes(header + TEXT_PREFIX + first, whole_text_chars(b), second);
    header[TEXT_PREFIX + length] = 0;
    release_whole_text_selected(*dst, unique);
    *dst = header;
    return OK;
}

int rt_concat_whole(State *s, unsigned char **dst, unsigned char *a, unsigned char *b) {
    return concat_whole_selected(s, dst, a, b, false);
}

int rt_unique_concat_whole(State *s, unsigned char **dst, unsigned char *a, unsigned char *b) {
    return concat_whole_selected(s, dst, a, b, true);
}

static inline __attribute__((always_inline)) int extend_whole_selected(State *s, unsigned char **dst, unsigned char *suffix, bool unique) {
    size_t added = whole_text_length(suffix), previous = whole_text_length(*dst);
    if (!added) return OK;
    size_t length;
    if (!checked_text_length(previous, added, &length)) return failure(s, E_MEMORY);
    bool alias = suffix == *dst;
    if (!(unique ? reserve_unique_whole_text(s, dst, length, MAX_LENGTH) :
                        reserve_whole_text(s, dst, length, MAX_LENGTH))) return failure(s, E_MEMORY);
    if (alias) suffix = *dst;
    unsigned char *header = *dst;
    move_bytes(header + TEXT_PREFIX + previous, whole_text_chars(suffix), added);
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    header[TEXT_PREFIX + length] = 0;
    return OK;
}

int rt_extend_whole(State *s, unsigned char **dst, unsigned char *suffix) {
    return extend_whole_selected(s, dst, suffix, false);
}

int rt_unique_extend_whole(State *s, unsigned char **dst, unsigned char *suffix) {
    return extend_whole_selected(s, dst, suffix, true);
}

int rt_unique_extend_self(State *s, unsigned char **dst, unsigned char *suffix) {
    (void)suffix; /* same packet ABI as the general extension kernel */
    return extend_whole_selected(s, dst, *dst, true);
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
