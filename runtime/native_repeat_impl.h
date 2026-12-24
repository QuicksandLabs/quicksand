#ifndef QS_NATIVE_REPEAT_IMPL_H
#define QS_NATIVE_REPEAT_IMPL_H
#include "runtime.h"
#include "text_repeat_layout.h"

static inline __attribute__((always_inline)) int repeat_selected(State *s, unsigned char **dst,
        const unsigned char *text, size_t units, uint64_t times, unsigned info, bool unique) {
    bool grow = info & GROW_TEXT;
    size_t width = info & WIDE_TEXT ? 2 : 1;
    if (!times || negative(info & 255, times) || !units) {
        if (unique) rt_drop_unique_whole_text(dst);
        else rt_drop_whole_text(dst);
        return OK;
    }
    // A non-consuming repetition creates an independent whole string,
    // including at a runtime count of one. Only in-place growth or the
    // compiler-proved move helper may return the existing allocation.
    if (times == 1 && grow) return OK;
    size_t length;
    if (!checked_repeated_length(units, times, &length)) return failure(s, E_MEMORY);
    unsigned char *header;
    if (grow) {
        bool reserved = width == 2 ?
            (unique ? reserve_unique_whole_text16(s, dst, length, MAX_LENGTH) :
                      reserve_whole_text16(s, dst, length, MAX_LENGTH)) :
            (unique ? reserve_unique_whole_text(s, dst, length, MAX_LENGTH) :
                      reserve_whole_text(s, dst, length, MAX_LENGTH));
        if (!reserved) return failure(s, E_MEMORY);
        header = *dst;
    } else {
        Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + (length + 1) * width) :
                                     acquire(s, TEXT_PREFIX + (length + 1) * width);
        if (!fresh) return failure(s, E_MEMORY);
        header = fresh->data;
        move_bytes(header + TEXT_PREFIX, text, units * width);
    }
    unsigned char *out = header + TEXT_PREFIX;
    size_t filled = units;
    while (filled < length) {
        size_t n = repeat_copy_amount(filled, length);
        move_bytes(out + filled * width, out, n * width);
        filled += n;
    }
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(out + length * 2, 0);
    else out[length] = 0;
    if (!grow) {
        release_whole_text_selected(*dst, unique);
        *dst = header;
    }
    return OK;
}

#endif
