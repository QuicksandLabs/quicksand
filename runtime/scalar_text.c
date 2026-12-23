#include "runtime.h"

static inline __attribute__((always_inline)) int formatted_whole(State *s, unsigned char **dst, const char *text, size_t length, bool unique) {
    Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + length + 1) : acquire(s, TEXT_PREFIX + length + 1);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *header = fresh->data;
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    move_bytes(header + TEXT_PREFIX, text, length);
    header[TEXT_PREFIX + length] = 0;
    release_whole_text_selected(*dst, unique);
    *dst = header;
    return OK;
}

int rt_format_whole_integer(State *s, unsigned char **dst, uint64_t bits, unsigned is_signed) {
    char text[21];
    bool sign = is_signed && bits >> 63;
    size_t length = decimal(text, sign ? -bits : bits, sign);
    return formatted_whole(s, dst, text, length, false);
}

int rt_format_whole_flag(State *s, unsigned char **dst, uint64_t bits) {
    return formatted_whole(s, dst, bits ? "true" : "false", bits ? 4 : 5, false);
}

int rt_format_whole_float(State *s, unsigned char **dst, uint64_t bits, unsigned single) {
    char text[48];
    size_t length = real_text(text, real_bits(bits), single);
    return formatted_whole(s, dst, text, length, false);
}

int rt_unique_format_whole_integer(State *s, unsigned char **dst, uint64_t bits, unsigned is_signed) {
    char text[21];
    bool sign = is_signed && bits >> 63;
    size_t length = decimal(text, sign ? -bits : bits, sign);
    return formatted_whole(s, dst, text, length, true);
}

int rt_unique_format_whole_flag(State *s, unsigned char **dst, uint64_t bits) {
    return formatted_whole(s, dst, bits ? "true" : "false", bits ? 4 : 5, true);
}

int rt_unique_format_whole_float(State *s, unsigned char **dst, uint64_t bits, unsigned single) {
    char text[48];
    size_t length = real_text(text, real_bits(bits), single);
    return formatted_whole(s, dst, text, length, true);
}
