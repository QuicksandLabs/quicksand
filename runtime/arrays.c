#include "runtime.h"
#include "lazy_array_layout.h"

static int inline_storage(State *s, Value *v, unsigned char *storage, size_t count, Type type,
                          const RowLayout *layout) {
    size_t payload = array_payload(layout, type, count);
    if (!count || payload > MAX_STACK - ALLOCATION_ALIGNMENT) return failure(s, P_STACK);
    Allocation *p = (Allocation *)(void *)(storage + ALLOCATION_ALIGNMENT - sizeof(Allocation));
    if (reference_count(p)) return failure(s, P_STACK);
    p->references = 1;
    p->extent = STACK_ALLOCATION | (uint32_t)payload;
    size_t stride = layout ? 1 : string(type) ? text_width(type) : element_bytes(element(type));
    size_t prefix = string(type) ? TEXT_PREFIX : 0;
    if (layout || stride == sizeof(Value)) {
        prefix = MANAGED_PREFIX;
        set_managed_count(p, 0);
        set_stored_capacity(p, layout ? row_capacity(layout, payload) : 0);
        set_managed_layout(p, layout);
        if (!layout || layout->managed) p->extent |= MANAGED_LIST;
    }
    *v = (Value){.bits = (uintptr_t)(p->data + prefix), .owner = p, .stride = (int64_t)stride};
    return OK;
}

static void clear_units(unsigned char *dst, size_t bytes, bool lazy) {
#ifdef QS_THREADS
    LazyArrayLayout layout;
    if (lazy && lazy_array_layout((uintptr_t)dst, bytes, &layout)) {
        if (!linux_call(28, (long)(uintptr_t)(dst + layout.prefix), (long)layout.full, 4, 0, 0, 0)) {
            __builtin_memset(dst, 0, layout.prefix);
            dst += layout.prefix + layout.full;
            bytes = layout.tail;
        }
    }
#else
    (void)lazy;
#endif
    __builtin_memset(dst, 0, bytes);
}

void rt_zero_native_array(State *s, unsigned char *data, size_t bytes) {
    (void)s;
    clear_units(data, bytes, true);
}

int rt_array(State *s, Value *dst, Value *source, unsigned char *storage, uint64_t info, const RowLayout *layout) {
    size_t count = info >> 32;
    unsigned mode = array_mode(info);
    Type type = instruction_type(info);
    if (!count || count > MAX_LENGTH || mode > ARRAY_VALUES || (mode >= ARRAY_COPY && !source) ||
        (mode == ARRAY_TEXT ? !string(type) : !(type & LIST)) ||
        (layout && mode != ARRAY_COPY && mode != ARRAY_ELEMENTS) ||
        (mode == ARRAY_CHARS && unqualified(element(type)) != U8) ||
        ((mode == ARRAY_ZERO || mode == ARRAY_VALUES) && sequence(element(type))) ||
        (mode == ARRAY_VALUES && count > 64) ||
        (!(info & PACK_OWNED) && (!storage || (uintptr_t)storage % ALLOCATION_ALIGNMENT)))
        return failure(s, P_STACK);
    if (mode == ARRAY_COPY && (size_t)source->length != count) return failure(s, P_INDEX);
    if ((mode == ARRAY_TEXT || mode == ARRAY_CHARS) && (size_t)source->length > count) return failure(s, P_INDEX);
    Value v = {0};
    if (info & PACK_OWNED) {
        if (layout) {
            if (rt_rows_new(s, &v, layout, NULL, (unsigned)count)) return ERROR;
        } else if (allocate_value(s, &v, count, type)) return ERROR;
    } else if (inline_storage(s, &v, storage, count, type, layout)) return PANIC;
    if (mode == ARRAY_VALUES) {
        v.length = (int64_t)count;
        for (size_t j = 0; j < count; ++j)
            store_cell(data(v) + j * element_bytes(element(type)), source[j], element(type));
    } else if (mode == ARRAY_COPY) {
        int status = layout ? rt_rows_extend(s, &v, source) : rt_extend(s, &v, source, NULL, type);
        if (status) {
            release(v);
            return status;
        }
    } else if (mode == ARRAY_TEXT) {
        v.length = source->length;
        move_bytes(data(v),data(*source),(size_t)source->length*text_width(type));
        terminate_units(v, text_width(type));
    } else if (mode == ARRAY_CHARS || mode == ARRAY_ZERO) {
        v.length = (int64_t)count;
        size_t used = mode == ARRAY_CHARS ? (size_t)source->length : 0;
        if (used) move_bytes(data(v),data(*source),used);
        clear_units(data(v) + used, count * element_bytes(element(type)) - used, mode == ARRAY_ZERO && (info & PACK_LAZY));
    }
    replace(dst, v);
    return OK;
}
