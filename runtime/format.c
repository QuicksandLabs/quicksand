#include "header_list_api.h"
#include "swiss.h"
#include "native_swiss.h"
#include "native_print_buffer.h"
#include "nested_list_cells.h"

NATIVE_PRINT_WRITER

typedef bool (*Render)(Writer *, Value, Type);

enum { PRINT_BYTES = 1024 };

NATIVE_PRINT_REAL

int rt_print_integer(uint64_t bits, unsigned is_signed) {
    bool sign = is_signed && bits >> 63;
    char text[21];
    size_t length = decimal(text, sign ? -bits : bits, sign);
    return rt_output_zf(1, (const unsigned char *)text, length);
}

int rt_print_real(uint64_t bits, unsigned single) {
    char text[48];
    size_t length = real_text(text, real_bits(bits), single);
    return rt_output_zf(1, (const unsigned char *)text, length);
}

int rt_print_bool(uint64_t value) {
    const char *text = value ? "true" : "false";
    return rt_output_zf(1, (const unsigned char *)text, value ? 4 : 5);
}

NATIVE_PRINT_FLUSH

static bool add(Writer *w, Value text) {
    if (w->print && (size_t)text.length > w->capacity - w->length) {
        if (!flush(w)) return false;
        if ((size_t)text.length >= w->capacity) return write_all(1, text);
    }
    size_t limit = w->out ? w->capacity : MAX_LENGTH;
    if ((size_t)text.length > limit - w->length) return false;
    if (w->out) move_bytes(w->out+w->length,data(text),(size_t)text.length);
    w->length += text.length;
    return true;
}

static bool render(Writer *w, Value v, Type t) {
    t = unqualified(t);
    if (string(t)) return add(w, v);
    if (t == BOOL) return add(w, literal(v.bits ? "true" : "false"));
    if (t & LIST) {
        if (!add(w, literal("["))) return false;
        for (int64_t i = 0; i < v.length; ++i) {
            if (i && !add(w, literal(", "))) return false;
            if (!render(w, list_value(v, i, element(t)), element(t))) return false;
        }
        return add(w, literal("]"));
    }
    char buf[48];
    size_t length;
    if (floating(t)) {
        if (!w->real) return false;
        length = w->real(buf, real_bits(v.bits), t == F32);
    } else {
        bool sign = negative(t, v.bits);
        length = decimal(buf, sign ? -v.bits : v.bits, sign);
    }
    return add(w, bytes(buf, (int64_t)length));
}

static int format_value(State *s, Value *dst, Value v, Type type, Render body, RealText real) {
    Writer w = {0};
    w.real = real;
    if (!body(&w, v, type)) return failure(s, E_MEMORY);
    Value fresh = {0};
    if (allocate_value(s, &fresh, w.length, STR)) return ERROR;
    fresh.length = (int64_t)w.length;
    w.capacity = w.length;
    w.length = 0;
    w.out = data(fresh);
    if (!body(&w, v, type) || w.length != w.capacity) {
        release(fresh);
        return failure(s, E_MEMORY);
    }
    replace(dst, fresh);
    return OK;
}

int rt_format(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    return format_value(s, dst, *v, type, render, format_real);
}

int rt_format_plain(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    return format_value(s, dst, *v, type, render, NULL);
}

static bool render_parts(Writer *w, Value *parts, unsigned info, const unsigned char *types) {
    for (unsigned i = 0; i < (info & TEXT_PARTS); ++i)
        if (!render(w, parts[i], types[i])) return false;
    return true;
}

static int fixed_parts(State *s, Value *dst, Value *parts, unsigned char *scratch,
                       unsigned info, const unsigned char *types, RealText real) {
    Writer w = {.out = scratch + TEXT_PREFIX, .capacity = (info >> 16) * 16 - TEXT_PREFIX - 1, .real = real};
    if (!render_parts(&w, parts, info, types)) return failure(s, P_STACK);
    Value result = bytes(w.out, (int64_t)w.length);
    terminate_text(result);
    replace(dst, result);
    return OK;
}

int rt_format_fixed(State *s, Value *dst, Value *parts, unsigned char *scratch,
                    unsigned info, const unsigned char *types) {
    return fixed_parts(s, dst, parts, scratch, info, types, format_real);
}

int rt_format_fixed_plain(State *s, Value *dst, Value *parts, unsigned char *scratch,
                          unsigned info, const unsigned char *types) {
    return fixed_parts(s, dst, parts, scratch, info, types, NULL);
}

static int allocated_parts(State *s, Value *dst, Value *parts, unsigned info,
                           const unsigned char *types, RealText real) {
    Writer w = {0};
    w.real = real;
    if (!render_parts(&w, parts, info, types)) return failure(s, E_MEMORY);
    Value fresh = {0};
    if (allocate_value(s, &fresh, w.length, STR)) return ERROR;
    fresh.length = (int64_t)w.length;
    w.capacity = w.length;
    w.length = 0;
    w.out = data(fresh);
    if (!render_parts(&w, parts, info, types) || w.length != w.capacity) {
        release(fresh);
        return failure(s, E_MEMORY);
    }
    replace(dst, fresh);
    return OK;
}

int rt_format_parts(State *s, Value *dst, Value *parts, Value *unused,
                    unsigned info, const unsigned char *types) {
    (void)unused;
    return allocated_parts(s, dst, parts, info, types, format_real);
}

int rt_format_parts_plain(State *s, Value *dst, Value *parts, Value *unused,
                          unsigned info, const unsigned char *types) {
    (void)unused;
    return allocated_parts(s, dst, parts, info, types, NULL);
}

static bool write_whole_text(const unsigned char *header) {
    size_t length = whole_text_length(header);
    return !length || rt_output_zf(1, header + TEXT_PREFIX, length) > 0;
}

#ifdef QS_THREADS
void start_output(State *s) {
    if (!s->writing) {
        stream_lock(&heap_root(s)->output_lock);
        s->writing = true;
    }
}

static void finish_output(State *s) {
    s->writing = false;
    stream_unlock(&heap_root(s)->output_lock);
}

int print_result(State *s, bool ok) {
    if (ok) return OK;
    finish_output(s);
    return failure(s, E_WRITE);
}

int rt_thread_print_end(State *s, Value *dst, Value *v) {
    (void)dst;
    start_output(s);
    bool ok = write_all(1, *v);
    finish_output(s);
    return ok ? OK : failure(s, E_WRITE);
}

int rt_thread_print_whole_end(State *s, const unsigned char *header) {
    start_output(s);
    bool ok = write_whole_text(header);
    finish_output(s);
    return ok ? OK : failure(s, E_WRITE);
}
#else
static void start_output(State *s) {
    (void)s;
}

static int print_result(State *s, bool ok) {
    return ok ? OK : failure(s, E_WRITE);
}
#endif

int rt_print_whole(State *s, const unsigned char *header) {
    start_output(s);
    return print_result(s, write_whole_text(header));
}

int rt_print_text(State *s, Value *dst, Value *v) {
    (void)dst;
    start_output(s);
    return print_result(s, write_all(1, *v));
}

int rt_print_flag(State *s, uint64_t bits) {
    start_output(s);
    return print_result(s, rt_print_bool(bits) > 0);
}

int rt_print_word(State *s, uint64_t bits, unsigned is_signed) {
    start_output(s);
    return print_result(s, rt_print_integer(bits, is_signed) > 0);
}

int rt_print_float(State *s, uint64_t bits, unsigned single) {
    start_output(s);
    return print_result(s, rt_print_real(bits, single) > 0);
}

static int print_list(State *s, Value v, Type type, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true, .real = real};
    start_output(s);
    return print_result(s, render(&output, v, type) && flush(&output));
}

int rt_print_list(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
    return print_list(s, *v, type, NULL);
}

int rt_print_reals(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
    return print_list(s, *v, type, format_real);
}

NATIVE_PRINT_APPEND

int rt_print_header_list(State *s, const PackedList *list) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true};
    start_output(s);
    bool ok = add_print_bytes(&output, "[", 1);
    for (size_t i = 0; ok && i < list->length; ++i) {
        if (i && !add_print_bytes(&output, ", ", 2)) { ok = false; break; }
        unsigned char *header;
        __builtin_memcpy(&header, list->allocation->data + i * sizeof(header), sizeof(header));
        size_t n = whole_text_length(header);
        if (n) ok = add_print_bytes(&output, (const char *)whole_text_chars(header), n);
    }
    return print_result(s, ok && add_print_bytes(&output, "]", 1) && flush(&output));
}

int rt_print_nested_header_list(State *s,const PackedList *list) {
    unsigned char buffer[PRINT_BYTES];
    Writer output={.out=buffer,.capacity=sizeof(buffer),.print=true};
    start_output(s);
    bool ok=add_print_bytes(&output,"[",1);
    for (size_t i=0;ok && i<list->length;++i) {
        if (i && !add_print_bytes(&output,", ",2)) { ok=false;break; }
        NestedCell child=nested_cells(*list)[i];
        ok=add_print_bytes(&output,"[",1);
        for (size_t j=0;ok && j<child.length;++j) {
            if (j && !add_print_bytes(&output,", ",2)) { ok=false;break; }
            unsigned char *header;
            __builtin_memcpy(&header,child.allocation->data+j*sizeof(header),sizeof(header));
            size_t n=whole_text_length(header);
            if (n) ok=add_print_bytes(&output,(const char *)whole_text_chars(header),n);
        }
        ok=ok && add_print_bytes(&output,"]",1);
    }
    return print_result(s,ok && add_print_bytes(&output,"]",1) && flush(&output));
}

static inline __attribute__((always_inline)) bool append_packed_cells(Writer *output, const unsigned char *cursor,
                                                                        size_t count, Type item, RealText real) {
    bool ok = add_print_bytes(output, "[", 1);
    for (size_t i = 0; ok && i < count; ++i) {
        uint64_t bits = scalar_cell_bits(cursor + i * element_bytes(item), item);
        if (i && !add_print_bytes(output, ", ", 2)) { ok = false; break; }
        if (item == BOOL) ok = add_print_bytes(output, bits ? "true" : "false", bits ? 4 : 5);
        else {
            char text[48];
            size_t length;
            if (real) length = real(text, real_bits(bits), item == F32);
            else {
                bool sign = negative(item, bits);
                length = decimal(text, sign ? -bits : bits, sign);
            }
            ok = add_print_bytes(output, text, length);
        }
    }
    return ok && add_print_bytes(output, "]", 1);
}

static inline __attribute__((always_inline)) int print_packed(State *s, const unsigned char *cursor, size_t count, Type item, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true};
    start_output(s);
    return print_result(s, append_packed_cells(&output, cursor, count, item, real) && flush(&output));
}

static inline __attribute__((always_inline)) int print_nested_cells(State *s, const NestedCell *cells, size_t count,
                                                                    Type item, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true};
    start_output(s);
    bool ok = add_print_bytes(&output, "[", 1);
    for (size_t i = 0; ok && i < count; ++i) {
        if (i && !add_print_bytes(&output, ", ", 2)) { ok = false; break; }
        NestedCell cell = cells[i];
        ok = append_packed_cells(&output, cell.allocation ? cell.allocation->data : NULL, cell.length, item, real);
    }
    return print_result(s, ok && add_print_bytes(&output, "]", 1) && flush(&output));
}

#define PACKED_PRINTER(name, type, real) \
    int rt_print_packed_##name(State *s, const unsigned char *cursor, size_t count) { \
        return print_packed(s, cursor, count, type, real); \
    } \
    int rt_print_nested_##name(State *s, const PackedList *list) { \
        return print_nested_cells(s, list->allocation ? nested_cells(*list) : NULL, list->length, type, real); \
    } \
    int rt_print_nested_span_##name(State *s, const NestedCell *cells, size_t count) { \
        return print_nested_cells(s, cells, count, type, real); \
    }
PACKED_PRINTER(bool, BOOL, NULL)
PACKED_PRINTER(i8, I8, NULL)
PACKED_PRINTER(u8, U8, NULL)
PACKED_PRINTER(i16, I16, NULL)
PACKED_PRINTER(u16, U16, NULL)
PACKED_PRINTER(i32, I32, NULL)
PACKED_PRINTER(u32, U32, NULL)
PACKED_PRINTER(i64, I64, NULL)
PACKED_PRINTER(u64, U64, NULL)
PACKED_PRINTER(f32, F32, format_real)
PACKED_PRINTER(f64, F64, format_real)
#undef PACKED_PRINTER
NATIVE_PRINT_CELL

static int print_native_table(State *s, const PackedList *v, Type type, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true, .real = real};
    start_output(s);
    Type key = table_key(type), item = table_item(type);
    if (!v->length) return print_result(s, add_print_bytes(&output, item ? "{}" : "set()", item ? 2 : 5)
                                             && flush(&output));
    Swiss *t = native_swiss(v);
    bool ok = add_print_bytes(&output, "{", 1), first = true;
    for (uint32_t i = native_table_next(t, type, 0); ok && i < t->used; i = native_table_next(t, type, i + 1)) {
        if (!first) ok = add_print_bytes(&output, ", ", 2);
        first = false;
        ok = ok && print_native_cell(&output, key, native_table_read(t, type, i, false));
        if (item) ok = ok && add_print_bytes(&output, ": ", 2) &&
                            print_native_cell(&output, item, native_table_read(t, type, i, true));
    }
    return print_result(s, ok && add_print_bytes(&output, "}", 1) && flush(&output));
}

int rt_print_native_table(State *s, const PackedList *v, Type type) {
    return print_native_table(s, v, type, NULL);
}

int rt_print_native_real_table(State *s, const PackedList *v, Type type) {
    return print_native_table(s, v, type, format_real);
}

/* All keys are immutable headers; printing traverses native cells directly.
 * Wide and real variants are selected by the compiler so byte-only tables
 * do not link Unicode transcoding or floating formatting. */
static inline __attribute__((always_inline)) int print_static_text_table(State *s, const PackedList *v,
                                                                         Type type, bool wide, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true, .real = real};
    start_output(s);
    Type item = table_item(type);
    if (!v->length) return print_result(s, add_print_bytes(&output, item ? "{}" : "set()", item ? 2 : 5)
                                             && flush(&output));
    Swiss *t = native_swiss(v);
    bool ok = add_print_bytes(&output, "{", 1), first = true;
    for (uint32_t i = native_table_next(t, type, 0); ok && i < t->used; i = native_table_next(t, type, i + 1)) {
        if (!first) ok = add_print_bytes(&output, ", ", 2);
        first = false;
        unsigned char *header;
        __builtin_memcpy(&header, (unsigned char *)t + t->keys + (size_t)i * sizeof(header), sizeof(header));
        size_t n = whole_text_length(header);
        if (ok && n) {
            if (wide) {
                if (!flush(&output)) return print_result(s, false);
                if (rt_print_native16(s, whole_text_chars(header), n) != OK) return ERROR;
            } else ok = add_print_bytes(&output, (const char *)whole_text_chars(header), n);
        }
        if (item) ok = ok && add_print_bytes(&output, ": ", 2) &&
                            print_native_cell(&output, item, native_table_read(t, type, i, true));
    }
    return print_result(s, ok && add_print_bytes(&output, "}", 1) && flush(&output));
}

int rt_print_static_text_table(State *s, const PackedList *v, Type type) {
    return print_static_text_table(s, v, type, false, NULL);
}
int rt_print_static_text_real_table(State *s, const PackedList *v, Type type) {
    return print_static_text_table(s, v, type, false, format_real);
}
int rt_print_static_wide_table(State *s, const PackedList *v, Type type) {
    return print_static_text_table(s, v, type, true, NULL);
}
int rt_print_static_wide_real_table(State *s, const PackedList *v, Type type) {
    return print_static_text_table(s, v, type, true, format_real);
}

static bool render_cell(Writer *w, Value cell, Type type) {
    if (!wide_string(list_leaf(type))) return render(w, cell, type);
    if (w->print) return flush(w) && print_wide(cell, type);
    return format_wide(w->out, &w->length, cell, type) == R_OK;
}

static bool render_table(Writer *w, Value v, Type type, Render cell) {
    Type item = table_item(type);
    if (!v.length) return add(w, literal(item ? "{}" : "set()"));
    Swiss *t = swiss(v);
    if (!add(w, literal("{"))) return false;
    bool first = true;
    for (uint32_t i = table_next(t, 0); i < t->used; i = table_next(t, i + 1)) {
        if (!first && !add(w, literal(", "))) return false;
        first = false;
        if (!cell(w, table_read(v, i, false), table_key(type))) return false;
        if (item && (!add(w, literal(": ")) || !cell(w, table_read(v, i, true), item))) return false;
    }
    return add(w, literal("}"));
}

static int print_table(State *s, Value v, Type type, Render cell, RealText real) {
    unsigned char buffer[PRINT_BYTES];
    Writer output = {.out = buffer, .capacity = sizeof(buffer), .print = true, .real = real};
    start_output(s);
    return print_result(s, render_table(&output, v, type, cell) && flush(&output));
}

int rt_print_table(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
    return print_table(s, *v, type, render, NULL);
}

int rt_print_table_wide(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
    return print_table(s, *v, type, render_cell, NULL);
}

int rt_print_table_mixed(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
    return print_table(s, *v, type, render_cell, format_real);
}

int rt_print_table_real(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
    return print_table(s, *v, type, render, format_real);
}

static bool narrow_table(Writer *w, Value v, Type type) {
    return render_table(w, v, type, render);
}

static bool wide_table(Writer *w, Value v, Type type) {
    return render_table(w, v, type, render_cell);
}

int rt_format_table(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    return format_value(s, dst, *v, type, narrow_table, NULL);
}

int rt_format_table_real(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    return format_value(s, dst, *v, type, narrow_table, format_real);
}

int rt_format_table_wide(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    return format_value(s, dst, *v, type, wide_table, NULL);
}

int rt_format_table_mixed(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    return format_value(s, dst, *v, type, wide_table, format_real);
}
