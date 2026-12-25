#include "runtime.h"
#include "nested_list_cells.h"
#include "header_list_api.h"

void rt_text16(State *s, Value *dst, const unsigned char *text, Value *unused, uint64_t length) {
    (void)s;
    (void)unused;
    replace(dst, (Value){.bits = (uintptr_t)text, .length = (int64_t)length, .stride = 2});
}

int rt_transcode(State *s, Value *dst, Value *src, Value *unused, Type type) {
    (void)unused;
    bool wide = wide_string(type);
    bool ascii = unqualified(type) == ASCII;
    size_t n = (size_t)src->length;
    size_t length = wide ? to_utf16(NULL,data(*src),n) : from_utf16(NULL, data(*src), n, ascii);
    if (length == SIZE_MAX) return failure(s, E_ENCODING);
    Value out = {0};
    if (allocate_value(s, &out, length, type)) return ERROR;
    if (wide) to_utf16(data(out),data(*src),n);
    else from_utf16(data(out), data(*src), n, ascii);
    out.length = (int64_t)length;
    replace(dst, out);
    return OK;
}

/* Header length is in code units; physical width is selected by the
   statically typed operation, not stored in a runtime Value. */
static inline __attribute__((always_inline)) int transcode_native_selected(State *s, unsigned char **dst, const unsigned char *src, size_t n, Type type, bool unique) {
    if (n > MAX_LENGTH) return failure(s, E_MEMORY);
    bool wide = wide_string(type);
    bool ascii = unqualified(type) == ASCII;
    size_t length = wide ? to_utf16(NULL,src,n) : from_utf16(NULL, src, n, ascii);
    if (length == SIZE_MAX) return failure(s, E_ENCODING);
    size_t bytes;
    if (!checked_text_storage(length, wide ? 2 : 1, &bytes)) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, bytes) : acquire(s, bytes);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (wide) {
        to_utf16(out,src,n);
        store_unit16(out + length * 2, 0);
    } else {
        from_utf16(out, src, n, ascii);
        out[length] = 0;
    }
    release_whole_text_selected(*dst, unique);
    *dst = fresh->data;
    return OK;
}

int rt_transcode_native(State *s, unsigned char **dst, const unsigned char *src, size_t n, Type type) {
    return transcode_native_selected(s, dst, src, n, type, false);
}

int rt_unique_transcode_native(State *s, unsigned char **dst, const unsigned char *src, size_t n, Type type) {
    return transcode_native_selected(s, dst, src, n, type, true);
}

int rt_extend16(State *s, Value *dst, Value *src, Value *suffix) {
    (void)src;
    if (!suffix->length) return OK;
    size_t length = (size_t)dst->length + (size_t)suffix->length;
    if (!reserve_units(s, dst, length, MAX_LENGTH, 2)) return failure(s, E_MEMORY);
    move_bytes(data(*dst)+(size_t)dst->length*2,data(*suffix),(size_t)suffix->length*2);
    dst->length = (int64_t)length;
    terminate_units(*dst, 2);
    return OK;
}

static bool print_text16_span(const unsigned char *text, size_t length) {
    unsigned char buffer[256];
    size_t used = 0;
    for (size_t i = 0; i < length;) {
        if (used > sizeof(buffer) - 4) {
            if (rt_output_zf(1, buffer, used) <= 0) return false;
            used = 0;
        }
        uint32_t scalar;
        size_t units = decode_utf16(text + 2 * i, length - i, &scalar);
        if (!units) return false;
        used += encode_utf8(buffer + used, scalar);
        i += units;
    }
    return !used || rt_output_zf(1, buffer, used) > 0;
}

int rt_print_native16(State *s, const unsigned char *text, size_t length) {
#ifdef QS_THREADS
    start_output(s);
    return print_result(s, print_text16_span(text, length));
#else
    return print_text16_span(text, length) ? OK : failure(s, E_WRITE);
#endif
}

int rt_print_header_list16(State *s, const PackedList *list) {
#ifdef QS_THREADS
    start_output(s);
#endif
    bool ok = rt_output_zf(1, (const unsigned char *)"[", 1) > 0;
    for (size_t j = 0; ok && j < list->length; ++j) {
        if (j && rt_output_zf(1, (const unsigned char *)", ", 2) <= 0) { ok = false; break; }
        unsigned char *header;
        __builtin_memcpy(&header, list->allocation->data + j * sizeof(header), sizeof(header));
        ok = print_text16_span(whole_text_chars(header), whole_text_length(header));
    }
    ok = ok && rt_output_zf(1, (const unsigned char *)"]", 1) > 0;
#ifdef QS_THREADS
    return print_result(s, ok);
#else
    return ok ? OK : failure(s, E_WRITE);
#endif
}
int rt_print_nested_header_list16(State *s,const PackedList *list) {
#ifdef QS_THREADS
    start_output(s);
#endif
    bool ok=rt_output_zf(1,(const unsigned char *)"[",1)>0;
    for (size_t i=0;ok && i<list->length;++i) {
        if (i && rt_output_zf(1,(const unsigned char *)", ",2)<=0) { ok=false;break; }
        NestedCell child=nested_cells(*list)[i];
        ok=rt_output_zf(1,(const unsigned char *)"[",1)>0;
        for (size_t j=0;ok && j<child.length;++j) {
            if (j && rt_output_zf(1,(const unsigned char *)", ",2)<=0) { ok=false;break; }
            unsigned char *header;
            __builtin_memcpy(&header,child.allocation->data+j*sizeof(header),sizeof(header));
            ok=print_text16_span(whole_text_chars(header),whole_text_length(header));
        }
        ok=ok && rt_output_zf(1,(const unsigned char *)"]",1)>0;
    }
    ok=ok && rt_output_zf(1,(const unsigned char *)"]",1)>0;
#ifdef QS_THREADS
    return print_result(s,ok);
#else
    return ok ? OK : failure(s,E_WRITE);
#endif
}


bool print_wide(Value v, Type type) {
    if (!(type & LIST)) return print_text16_span(data(v), (size_t)v.length);
    if (!write_all(1, literal("["))) return false;
    for (int64_t j = 0; j < v.length; ++j) {
        if (j && !write_all(1, literal(", "))) return false;
        if (!print_wide(*item(v, j), element(type))) return false;
    }
    return write_all(1, literal("]"));
}

int rt_print16(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)dst;
    (void)unused;
#ifdef QS_THREADS
    start_output(s);
    return print_result(s, print_wide(*v, type));
#else
    return print_wide(*v, type) ? OK : failure(s, E_WRITE);
#endif
}

Reason format_wide(unsigned char *out, size_t *pos, Value v, Type type) {
    if (!(type & LIST)) {
        size_t n = from_utf16(out ? out + *pos : NULL, data(v), (size_t)v.length, false);
        if (n == SIZE_MAX) return E_ENCODING;
        *pos += n;
        return *pos > MAX_LENGTH ? E_MEMORY : R_OK;
    }
    if (out) out[*pos] = '[';
    ++*pos;
    for (int64_t j = 0; j < v.length; ++j) {
        if (j) {
            if (out) __builtin_memcpy(out + *pos, ", ", 2);
            *pos += 2;
        }
        Reason reason = format_wide(out, pos, *item(v, j), element(type));
        if (reason) return reason;
    }
    if (out) out[*pos] = ']';
    ++*pos;
    return *pos > MAX_LENGTH ? E_MEMORY : R_OK;
}

int rt_format16(State *s, Value *dst, Value *v, Value *unused, Type type) {
    (void)unused;
    size_t total = 0;
    Reason reason = format_wide(NULL, &total, *v, type);
    if (reason) return failure(s, reason);
    Value out = {0};
    if (allocate_value(s, &out, total, STR)) return ERROR;
    size_t pos = 0;
    reason = format_wide(data(out), &pos, *v, type);
    if (reason) {
        release(out);
        return failure(s, reason);
    }
    out.length = (int64_t)total;
    replace(dst, out);
    return OK;
}
