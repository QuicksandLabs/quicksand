#include "native_swiss.h"
#include "native_print_buffer.h"

NATIVE_PRINT_WRITER
enum { PRINT_BYTES = 1024 };
NATIVE_PRINT_REAL
NATIVE_PRINT_FLUSH
NATIVE_PRINT_APPEND
NATIVE_PRINT_CELL

#ifndef QS_THREADS
static void start_output(State *s) { (void)s; }
static int print_result(State *s, bool ok) { return ok ? OK : failure(s, E_WRITE); }
#endif

/* Static item headers use the same streaming formatter as keys but the
 * scalar key column retains its own width. Keep the byte and wide entry
 * points separate so byte-only programs do not acquire a transcoder. */
static inline __attribute__((always_inline)) int print_static_item_table(State *s, const PackedList *v,
                                                                         Type type, bool wide, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true, .real = real};
    start_output(s);
    if (!v->length) return print_result(s, add_print_bytes(&output, "{}", 2) && flush(&output));
    Swiss *t = native_swiss(v);
    Type key = table_key(type);
    bool ok = add_print_bytes(&output, "{", 1), first = true;
    for (uint32_t i = native_table_next(t, type, 0); ok && i < t->used; i = native_table_next(t, type, i + 1)) {
        if (!first) ok = add_print_bytes(&output, ", ", 2);
        first = false;
        ok = ok && print_native_cell(&output, key, native_table_read(t, type, i, false)) &&
             add_print_bytes(&output, ": ", 2);
        unsigned char *header;
        __builtin_memcpy(&header, (unsigned char *)t + t->values + (size_t)i * sizeof(header), sizeof(header));
        size_t n = whole_text_length(header);
        if (ok && n) {
            if (wide) {
                if (!flush(&output)) return print_result(s, false);
                if (rt_print_native16(s, whole_text_chars(header), n) != OK) return ERROR;
            } else ok = add_print_bytes(&output, (const char *)whole_text_chars(header), n);
        }
    }
    return print_result(s, ok && add_print_bytes(&output, "}", 1) && flush(&output));
}
int rt_print_static_item_table(State *s, const PackedList *v, Type type) {
    return print_static_item_table(s, v, type, false, NULL);
}
int rt_print_static_item_real_table(State *s, const PackedList *v, Type type) {
    return print_static_item_table(s, v, type, false, format_real);
}
int rt_print_static_item_wide_table(State *s, const PackedList *v, Type type) {
    return print_static_item_table(s, v, type, true, NULL);
}
int rt_print_static_item_wide_real_table(State *s, const PackedList *v, Type type) {
    return print_static_item_table(s, v, type, true, format_real);
}
