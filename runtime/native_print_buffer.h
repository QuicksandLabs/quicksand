#ifndef QS_NATIVE_PRINT_BUFFER_H

#define QS_NATIVE_PRINT_BUFFER_H



/* Shared buffer primitives for independently linked native print kernels. */

#define NATIVE_PRINT_WRITER \
typedef size_t (*RealText)(char *, double, bool); \
 \
typedef struct { \
    unsigned char *out; \
    size_t length, capacity; \
    bool print; \
    RealText real; \
} Writer;

#define NATIVE_PRINT_REAL \
static size_t format_real(char *dest, double value, bool single) { \
    return real_text(dest, value, single); \
}

#define NATIVE_PRINT_FLUSH \
static bool flush(Writer *w) { \
    bool ok = !w->length || rt_output_zf(1, w->out, w->length) > 0; \
    w->length = 0; \
    return ok; \
}

#define NATIVE_PRINT_APPEND \
static bool add_print_bytes(Writer *w, const char *p, size_t length) { \
    if (!span_fits(w->capacity, w->length, length) && !flush(w)) return false; \
    if (length > w->capacity) return rt_output_zf(1, (const unsigned char *)p, length) > 0; \
    move_bytes(w->out + w->length, p, length); \
    w->length += length; \
    return true; \
}

#define NATIVE_PRINT_CELL \
static bool print_native_cell(Writer *w, Type type, uint64_t bits) { \
    type = unqualified(type) & ~WRAP; \
    if (type == BOOL) return add_print_bytes(w, bits ? "true" : "false", bits ? 4 : 5); \
    char text[48]; \
    size_t length; \
    if (floating(type)) { \
        if (!w->real) return false; \
        length = w->real(text, real_bits(bits), type == F32); \
    } else { \
        bool sign = negative(type, bits); \
        length = decimal(text, sign ? -bits : bits, sign); \
    } \
    return add_print_bytes(w, text, length); \
}

#endif
