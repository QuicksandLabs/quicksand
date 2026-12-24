#include "runtime.h"
#include "format_layout.h"

typedef size_t (*NativeRealText)(char *, double, bool);

static size_t native_real_text(char *text, double value, bool single) {
    return real_text(text, value, single);
}

static bool render_native_parts(unsigned char *out, size_t *length, size_t limit,
                                const uint64_t *parts, unsigned count, const unsigned char *types,
                                NativeRealText real) {
    size_t total = 0;
    for (unsigned j = 0; j < count; ++j) {
        Type type = unqualified(types[j]);
        const char *text;
        size_t size;
        char scratch[48];
        uint64_t bits = *parts++;
        if (byte_string(type)) {
            text = (const char *)(uintptr_t)bits;
            size = (size_t)*parts++;
        } else if (type == BOOL) {
            text = bits ? "true" : "false";
            size = bits ? 4 : 5;
        } else if (floating(type)) {
            if (!real) return false;
            size = real(scratch, real_bits(bits), type == F32);
            text = scratch;
        } else {
            if (!integer(type)) return false;
            bool sign = negative(type, bits);
            size = decimal(scratch, sign ? -bits : bits, sign);
            text = scratch;
        }
        size_t next;
        if (!format_length_step(total, limit, size, &next)) return false;
        if (out && size) move_bytes(out + total, text, size);
        total = next;
    }
    *length = total;
    return true;
}

static inline __attribute__((always_inline)) int native_format_parts(State *s, unsigned char **dst,
                               const uint64_t *parts, unsigned count, const unsigned char *types,
                               NativeRealText real, bool unique) {
    size_t length;
    if (!render_native_parts(NULL, &length, MAX_LENGTH, parts, count, types, real)) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + length + 1) : acquire(s, TEXT_PREFIX + length + 1);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *header = fresh->data;
    size_t written;
    if (!render_native_parts(header + TEXT_PREFIX, &written, length, parts, count, types, real) || written != length) {
        release_whole_text_selected(header, unique);
        return failure(s, E_MEMORY);
    }
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    header[TEXT_PREFIX + length] = 0;
    release_whole_text_selected(*dst, unique);
    *dst = header;
    return OK;
}

int rt_format_native_parts_plain(State *s, unsigned char **dst, const uint64_t *parts,
                                 unsigned count, const unsigned char *types) {
    return native_format_parts(s, dst, parts, count, types, NULL, false);
}

int rt_format_native_parts(State *s, unsigned char **dst, const uint64_t *parts,
                           unsigned count, const unsigned char *types) {
    return native_format_parts(s, dst, parts, count, types, native_real_text, false);
}


int rt_unique_format_native_parts_plain(State *s, unsigned char **dst, const uint64_t *parts,
                                        unsigned count, const unsigned char *types) {
    return native_format_parts(s, dst, parts, count, types, NULL, true);
}

int rt_unique_format_native_parts(State *s, unsigned char **dst, const uint64_t *parts,
                                  unsigned count, const unsigned char *types) {
    return native_format_parts(s, dst, parts, count, types, native_real_text, true);
}

static int native_fixed_parts(State *s, unsigned char **dst, const uint64_t *parts, unsigned char *scratch,
                              unsigned info, const unsigned char *types, NativeRealText real) {
    size_t length, capacity;
    if (!format_fixed_capacity(info >> 16, &capacity)) return failure(s, P_STACK);
    if (!render_native_parts(scratch + TEXT_PREFIX, &length, capacity, parts, info & TEXT_PARTS, types, real))
        return failure(s, P_STACK);
    __builtin_memcpy(scratch, &length, TEXT_PREFIX);
    scratch[TEXT_PREFIX + length] = 0;
    *dst = scratch;
    return OK;
}

int rt_format_native_fixed_plain(State *s, unsigned char **dst, const uint64_t *parts, unsigned char *scratch,
                                 unsigned info, const unsigned char *types) {
    return native_fixed_parts(s, dst, parts, scratch, info, types, NULL);
}

int rt_format_native_fixed(State *s, unsigned char **dst, const uint64_t *parts, unsigned char *scratch,
                           unsigned info, const unsigned char *types) {
    return native_fixed_parts(s, dst, parts, scratch, info, types, native_real_text);
}
