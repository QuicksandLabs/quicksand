#include "runtime.h"

static inline void store_scalar_cell(unsigned char *p, uint64_t bits, Type type) {
    switch (unqualified(type) & ~WRAP) {
    case BOOL: case I8: case U8: *p = (unsigned char)bits; break;
    case I16: case U16: __builtin_memcpy(p, &bits, 2); break;
    case I32: case U32: __builtin_memcpy(p, &bits, 4); break;
    case I64: case U64: case F64: __builtin_memcpy(p, &bits, 8); break;
    case F32: {
        float n = (float)real_bits(bits);
        __builtin_memcpy(p, &n, sizeof(n));
        break;
    }
    }
}

void release_packed(PackedList list) {
    Allocation *owner = list.allocation;
    if (owner && drop_reference(owner)) reclaim(owner);
}

void rt_drop_packed(PackedList *list) {
    release_packed(*list);
    *list = (PackedList){0};
}

void rt_copy_packed(PackedList *dst, const PackedList *src) {
    if (dst == src) return;
    PackedList list = *src;
    retain_reference(list.allocation);
    release_packed(*dst);
    *dst = list;
}

void rt_move_packed(PackedList *dst, PackedList *src) {
    if (dst == src) return;
    PackedList list = *src;
    *src = (PackedList){0};
    release_packed(*dst);
    *dst = list;
}

int rt_new_packed(State *s, PackedList *dst, unsigned info) {
    size_t capacity = list_reserve(info), width = element_bytes(element(instruction_type(info)));
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *owner = capacity ? acquire(s, capacity * width) : NULL;
    if (capacity && !owner) return failure(s, E_MEMORY);
    release_packed(*dst);
    *dst = (PackedList){.allocation = owner};
    return OK;
}

int rt_clone_packed(State *s, PackedList *dst, const PackedList *src, Type type) {
    size_t length = src->length, width = element_bytes(element(type));
    Allocation *owner = length ? acquire(s, length * width) : NULL;
    if (length && !owner) return failure(s, E_MEMORY);
    if (length) move_bytes(owner->data, packed_data(src), length * width);
    release_packed(*dst);
    *dst = (PackedList){owner, length};
    return OK;
}

static int packed_room(State *s, PackedList *list, size_t extra, size_t width) {
    size_t length = list->length, needed = length + extra;
    if (needed > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *owner = list->allocation;
    bool exclusive = owner && exclusive_owner(owner);
    if (exclusive && needed * width <= payload_bytes(owner)) return OK;
    if (!needed) return OK;
    size_t capacity = extra && needed < 2 * length ? 2 * length : needed;
    size_t available = available_heap(s);
    bool remap = !s->region && exclusive && direct_block(owner);
    if (remap) available += allocated_bytes(owner);
    if (capacity > MAX_LENGTH || block_bytes(capacity * width) > available) capacity = needed;
    if (remap) {
        Allocation *grown = grow_direct(s, owner, capacity * width);
        if (!grown) return failure(s, E_MEMORY);
        list->allocation = grown;
        return OK;
    }
    Allocation *fresh = acquire(s, capacity * width);
    if (!fresh) return failure(s, E_MEMORY);
    move_bytes(fresh->data, packed_data(list), length * width);
    release_packed(*list);
    list->allocation = fresh;
    return OK;
}

int rt_push_packed(State *s, PackedList *list, uint64_t bits, Type type) {
    Type item = element(type);
    size_t width = element_bytes(item);
    if (packed_room(s, list, 1, width)) return ERROR;
    store_scalar_cell(list->allocation->data + list->length * width, bits, item);
    ++list->length;
    return OK;
}

int rt_set_packed(State *s, PackedList *list, uint64_t bits, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    Type item = element(instruction_type(flags));
    size_t width = element_bytes(item);
    if (packed_room(s, list, 0, width)) return ERROR;
    store_scalar_cell(list->allocation->data + (size_t)pos * width, bits, item);
    return OK;
}
