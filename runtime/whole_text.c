#include "runtime.h"

int rt_concat_whole(State *s, unsigned char **dst, unsigned char *a, unsigned char *b) {
    size_t first = whole_text_length(a), second = whole_text_length(b);
    if (first > MAX_LENGTH || second > MAX_LENGTH - first) return failure(s, E_MEMORY);
    size_t length = first + second;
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
    if (previous > MAX_LENGTH || added > MAX_LENGTH - previous) return failure(s, E_MEMORY);
    size_t length = previous + added;
    bool alias = suffix == *dst;
    if (!reserve_whole_text(s, dst, length, MAX_LENGTH)) return failure(s, E_MEMORY);
    if (alias) suffix = *dst;
    unsigned char *header = *dst;
    move_bytes(header + TEXT_PREFIX + previous, whole_text_chars(suffix), added);
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    header[TEXT_PREFIX + length] = 0;
    return OK;
}
