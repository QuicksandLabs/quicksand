#include "runtime.h"

/* UTF-16 specialization of the whole-text kernels. Lengths count units,
   and the compiler selects this fixed-width code; byte strings keep their
   existing kernels and no runtime width/tag dispatch is needed. */
int rt_join_whole16(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info) {
    bool grow = info & GROW_TEXT;
    unsigned count = info & TEXT_PARTS;
    size_t start = grow ? whole_text_length(*dst) : 0, length = start;
    for (unsigned j = 0; j < count; ++j)
        if (!checked_text_length(length, whole_text_length(parts[j]), &length)) return failure(s, E_MEMORY);
    unsigned char *header;
    if (grow) {
        if (length == start) return OK;
        if (!reserve_whole_text16(s, dst, length, MAX_LENGTH)) return failure(s, E_MEMORY);
        header = *dst;
    } else {
        Allocation *fresh = acquire(s, TEXT_PREFIX + (length + 1) * 2);
        if (!fresh) return failure(s, E_MEMORY);
        header = fresh->data;
    }
    unsigned char *out = header + TEXT_PREFIX + start * 2;
    for (unsigned j = 0; j < count; ++j) {
        size_t n = whole_text_length(parts[j]);
        move_bytes(out, whole_text_chars(parts[j]), n * 2);
        out += n * 2;
    }
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    store_unit16(header + TEXT_PREFIX + length * 2, 0);
    if (!grow) {
        release_whole_text(*dst);
        *dst = header;
    }
    return OK;
}

int rt_concat_whole16(State *s, unsigned char **dst, unsigned char *a, unsigned char *b) {
    size_t first = whole_text_length(a), second = whole_text_length(b);
    size_t length;
    if (!checked_text_length(first, second, &length)) return failure(s, E_MEMORY);
    Allocation *fresh = acquire(s, TEXT_PREFIX + (length + 1) * 2);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *header = fresh->data;
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    move_bytes(header + TEXT_PREFIX, whole_text_chars(a), first * 2);
    move_bytes(header + TEXT_PREFIX + first * 2, whole_text_chars(b), second * 2);
    store_unit16(header + TEXT_PREFIX + length * 2, 0);
    release_whole_text(*dst);
    *dst = header;
    return OK;
}

int rt_extend_whole16(State *s, unsigned char **dst, unsigned char *suffix) {
    size_t added = whole_text_length(suffix), previous = whole_text_length(*dst);
    if (!added) return OK;
    size_t length;
    if (!checked_text_length(previous, added, &length)) return failure(s, E_MEMORY);
    bool alias = suffix == *dst;
    if (!reserve_whole_text16(s, dst, length, MAX_LENGTH)) return failure(s, E_MEMORY);
    if (alias) suffix = *dst;
    unsigned char *header = *dst;
    move_bytes(header + TEXT_PREFIX + previous * 2, whole_text_chars(suffix), added * 2);
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    store_unit16(header + TEXT_PREFIX + length * 2, 0);
    return OK;
}
