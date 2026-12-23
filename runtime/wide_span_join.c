#include "runtime.h"

static inline __attribute__((always_inline)) int join_wide_spans(State *s, unsigned char **dst,
                                                                const TextBytes *parts, unsigned count, bool grow, bool unique) {
    size_t start = grow ? whole_text_length(*dst) : 0, length = start;
    for (unsigned j = 0; j < count; ++j)
        if (!checked_text_length(length, parts[j].length, &length)) return failure(s, E_MEMORY);
    uintptr_t old = grow ? (uintptr_t)whole_text_chars(*dst) : 0;
    unsigned char *header;
    if (grow) {
        if (length == start) return OK;
        if (!(unique ? reserve_unique_whole_text16(s, dst, length, MAX_LENGTH) :
                        reserve_whole_text16(s, dst, length, MAX_LENGTH))) return failure(s, E_MEMORY);
        header = *dst;
    } else {
        Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + (length + 1) * 2) : acquire(s, TEXT_PREFIX + (length + 1) * 2);
        if (!fresh) return failure(s, E_MEMORY);
        header = fresh->data;
    }
    unsigned char *out = header + TEXT_PREFIX + start * 2;
    for (unsigned j = 0; j < count; ++j) {
        uintptr_t address = parts[j].address;
        size_t n = parts[j].length;
        size_t offset;
        if (grow && checked_text_alias_offset(old, start * 2, address, n * 2, &offset))
            address = (uintptr_t)(header + TEXT_PREFIX + offset);
        if (n) move_bytes(out, (const unsigned char *)address, n * 2);
        out += n * 2;
    }
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    store_unit16(header + TEXT_PREFIX + length * 2, 0);
    if (!grow) {
        release_whole_text_selected(*dst, unique);
        *dst = header;
    }
    return OK;
}

int rt_concat_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count) {
    return join_wide_spans(s, dst, parts, count, false, false);
}

int rt_extend_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count) {
    return join_wide_spans(s, dst, parts, count, true, false);
}


int rt_unique_concat_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count) {
    return join_wide_spans(s, dst, parts, count, false, true);
}

int rt_unique_extend_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count) {
    return join_wide_spans(s, dst, parts, count, true, true);
}
