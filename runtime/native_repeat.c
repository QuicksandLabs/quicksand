#include "runtime.h"
#include "text_repeat_layout.h"

int rt_repeat_native(State *s, unsigned char **dst, const unsigned char *text,
                     size_t units, uint64_t times, unsigned info) {
    bool grow = info & GROW_TEXT;
    size_t width = info & WIDE_TEXT ? 2 : 1;
    if (!times || negative(info & 255, times) || !units) {
        rt_drop_whole_text(dst);
        return OK;
    }
    if (times == 1) {
        if (grow) return OK;
        return failure(s, E_MEMORY);
    }
    size_t length;
    if (!checked_repeated_length(units, times, &length)) return failure(s, E_MEMORY);
    unsigned char *header;
    if (grow) {
        bool reserved = width == 2 ? reserve_whole_text16(s, dst, length, MAX_LENGTH) :
                                     reserve_whole_text(s, dst, length, MAX_LENGTH);
        if (!reserved) return failure(s, E_MEMORY);
        header = *dst;
    } else {
        Allocation *fresh = acquire(s, TEXT_PREFIX + (length + 1) * width);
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
        release_whole_text(*dst);
        *dst = header;
    }
    return OK;
}

int rt_repeat_owned_native(State *s, unsigned char **dst, const unsigned char *text,
                           size_t units, uint64_t times, unsigned info) {
    if (times != 1 || !units) return rt_repeat_native(s, dst, text, units, times, info);
    unsigned char *header = (unsigned char *)(uintptr_t)(text - TEXT_PREFIX);
    retain_reference(whole_text_owner(header));
    release_whole_text(*dst);
    *dst = header;
    return OK;
}
