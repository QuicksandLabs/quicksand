#include "swiss.h"

/* Explicit copy, also in the remaining legacy calling convention. Copy
 * every owned sequence recursively instead of retaining a managed child
 * and permitting its first mutation to allocate implicitly. */
static int clone_sequence(State *s, Value *dst, Value src, Type type) {
    Value fresh = {0};
    if (allocate_value(s, &fresh, (size_t)src.length, type)) return ERROR;
    fresh.length = src.length;
    size_t width=(type&LIST)?element_bytes(element(type)):text_width(type);
    if (width==sizeof(Value)) {
        Type element_type = element(type);
        for (int64_t i = 0; i < src.length; ++i) {
            Value entry = {0};
            if (clone_sequence(s, &entry, *item(src, i), element_type)) {
                release(fresh);
                return ERROR;
            }
            *item(fresh, i) = entry;
            set_managed_count(fresh.owner, (size_t)i + 1);
        }
    } else {
        if (src.length) move_bytes(data(fresh),data(src),(size_t)src.length*width);
        if (!(type & LIST)) terminate_units(fresh, text_width(type));
    }
    replace(dst, fresh);
    return OK;
}

int rt_clone_owned_table(State *s, Value *dst, const Value *src, Type type) {
    if (!src->length) {
        replace(dst, (Value){0});
        return OK;
    }
    Swiss *source = swiss(*src);
    uint32_t capacity = source->mask + 1;
    Value fresh = {0}, seed = number(source->seed);
    if (rt_table_new(s, &fresh, table_limit(capacity), &seed, type | TABLE_FIXED)) return ERROR;
    TableStorage layout = table_storage(type, capacity);
    // The prefix contains zero-initialized managed cells. Copy the entire
    // control/index/scalar region, but never a managed reference descriptor.
    move_bytes(data(fresh), data(*src), layout.bytes - layout.header);
    fresh.length = src->length;
    Swiss *table = swiss(fresh);
    Type key = table_key(type), value = table_item(type);
    for (uint32_t i = table_next(source, 0); i < source->used; i = table_next(source, i + 1)) {
        if (sequence(key) && clone_sequence(s, item(table_column(fresh, table->keys, key), i),
                                                 table_read(*src, i, false), key)) goto failed;
        if (sequence(value) && clone_sequence(s, item(table_column(fresh, table->values, value), i),
                                                   table_read(*src, i, true), value)) goto failed;
    }
    replace(dst, fresh);
    return OK;
failed:
    release(fresh);
    return ERROR;
}
