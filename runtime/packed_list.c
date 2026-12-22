#define QS_INLINE_HEAP_QUERY
#define QS_INLINE_SCALAR_COMPARE
#include "runtime.h"
#include "slice_layout.h"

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

static void release_packed_owner(Allocation *owner) {
    if (owner && drop_reference(owner)) reclaim(owner);
}

void release_packed(PackedList list) {
    release_packed_owner(list.allocation);
}

void release_packed_frame(const void *slots, size_t count) {
    const unsigned char *p = slots;
    for (size_t i = 0; i < count; ++i, p += sizeof(PackedList)) {
        Allocation *owner;
        __builtin_memcpy(&owner, p, sizeof(owner));
        release_packed_owner(owner);
    }
}

void release_dynamic_frame(const void *slots, size_t count) {
    const unsigned char *p = slots;
    for (size_t i = 0; i < count; ++i, p += sizeof(DynamicSlice)) {
        Allocation *owner;
        __builtin_memcpy(&owner, p, sizeof(owner));
        release_packed_owner(owner);
    }
}

void rt_drop_dynamic_slice(DynamicSlice *slice) {
    release_packed_owner(slice->allocation);
    *slice = (DynamicSlice){0};
}

void rt_copy_dynamic_slice(DynamicSlice *dst, const DynamicSlice *src) {
    if (dst == src) return;
    DynamicSlice slice = *src;
    retain_reference(slice.allocation);
    release_packed_owner(dst->allocation);
    *dst = slice;
}

void rt_move_dynamic_slice(DynamicSlice *dst, DynamicSlice *src) {
    if (dst == src) return;
    DynamicSlice slice = *src;
    *src = (DynamicSlice){0};
    release_packed_owner(dst->allocation);
    *dst = slice;
}

static inline __attribute__((always_inline)) int borrowed_view(State *s, BorrowedSpan *dst, const BorrowedSpan *src,
                         const int64_t *bounds, unsigned flags, int32_t stride, bool dynamic) {
    BorrowedWindow window;
    Reason reason = borrowed_window((uint32_t)src->length_stride, bounds[0], bounds[1], bounds[2],
                                     flags, stride, dynamic, &window);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->data;
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length_stride};
    return OK;
}

int rt_view_borrowed_unit_step(State *s, BorrowedSpan *dst, const BorrowedSpan *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    BorrowedWindow window;
    Reason reason = borrowed_unit_window((uint32_t)src->length_stride, bounds[0], bounds[1], bounds[2],
                                          flags, stride, &window);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->data;
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length_stride};
    return OK;
}

int rt_view_borrowed(State *s, BorrowedSpan *dst, const BorrowedSpan *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    return borrowed_view(s, dst, src, bounds, flags, stride, false);
}

int rt_view_borrowed_dynamic(State *s, BorrowedSpan *dst, const BorrowedSpan *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    return borrowed_view(s, dst, src, bounds, flags, stride, true);
}

static int make_dynamic_slice(State *s, DynamicSlice *dst, Allocation *allocation, uint32_t offset,
                              uint32_t length, const int64_t *bounds, unsigned flags, int32_t stride, bool move) {
    SliceWindow window;
    Reason reason = strided_window(length, bounds[0], bounds[1], bounds[2], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    int32_t next;
    if (!checked_dynamic_stride(stride, bounds[2], window.length, &next)) return failure(s, P_STRIDE);
    if (window.length) offset = slice_strided_offset(offset, window.first, stride);
    if (!move) retain_reference(allocation);
    release_packed_owner(dst->allocation);
    *dst = (DynamicSlice){allocation, window.length, offset, next};
    return OK;
}

int rt_view_dynamic_packed(State *s, DynamicSlice *dst, const PackedList *src, const int64_t *bounds, unsigned flags) {
    int32_t stride = (int32_t)element_bytes(element(instruction_type(flags)));
    return make_dynamic_slice(s, dst, src->allocation, 0, (uint32_t)src->length, bounds, flags, stride, false);
}

int rt_move_view_dynamic_packed(State *s, DynamicSlice *dst, PackedList *src, const int64_t *bounds, unsigned flags) {
    int32_t stride = (int32_t)element_bytes(element(instruction_type(flags)));
    int status = make_dynamic_slice(s, dst, src->allocation, 0, (uint32_t)src->length, bounds, flags, stride, true);
    if (!status) *src = (PackedList){0};
    return status;
}

int rt_view_dynamic_static(State *s, DynamicSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    return make_dynamic_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, stride, false);
}

int rt_move_view_dynamic_static(State *s, DynamicSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    int status = make_dynamic_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, stride, true);
    if (!status) *src = (PackedSlice){0};
    return status;
}

int rt_view_dynamic_slice(State *s, DynamicSlice *dst, const DynamicSlice *src, const int64_t *bounds, unsigned flags) {
    return make_dynamic_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, src->stride, false);
}

int rt_move_view_dynamic_slice(State *s, DynamicSlice *dst, DynamicSlice *src, const int64_t *bounds, unsigned flags) {
    if (dst == src) return rt_view_dynamic_slice(s, dst, src, bounds, flags);
    int status = make_dynamic_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, src->stride, true);
    if (!status) *src = (DynamicSlice){0};
    return status;
}

void rt_drop_slice(PackedSlice *slice) {
    release_packed_owner(slice->allocation);
    *slice = (PackedSlice){0};
}

void rt_copy_slice(PackedSlice *dst, const PackedSlice *src) {
    if (dst == src) return;
    PackedSlice slice = *src;
    retain_reference(slice.allocation);
    release_packed_owner(dst->allocation);
    *dst = slice;
}

void rt_move_slice(PackedSlice *dst, PackedSlice *src) {
    if (dst == src) return;
    PackedSlice slice = *src;
    *src = (PackedSlice){0};
    release_packed_owner(dst->allocation);
    *dst = slice;
}

static int make_contiguous_slice(State *s, PackedSlice *dst, Allocation *allocation,
                                 uint32_t offset, uint32_t length, const int64_t *bounds, unsigned flags, bool move) {
    SliceWindow window;
    Reason reason = contiguous_window(length, bounds[0], bounds[1], bounds[2], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) offset = slice_byte_offset(offset, window.first,
                                                  element_bytes(element(instruction_type(flags))));
    if (!move) retain_reference(allocation);
    release_packed_owner(dst->allocation);
    *dst = (PackedSlice){allocation, window.length, offset};
    return OK;
}

int rt_view_packed(State *s, PackedSlice *dst, const PackedList *src, const int64_t *bounds, unsigned flags) {
    return make_contiguous_slice(s, dst, src->allocation, 0, (uint32_t)src->length, bounds, flags, false);
}

int rt_view_slice(State *s, PackedSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags) {
    return make_contiguous_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, false);
}

int rt_move_view_packed(State *s, PackedSlice *dst, PackedList *src, const int64_t *bounds, unsigned flags) {
    int status = make_contiguous_slice(s, dst, src->allocation, 0, (uint32_t)src->length, bounds, flags, true);
    if (!status) *src = (PackedList){0};
    return status;
}

int rt_move_view_slice(State *s, PackedSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags) {
    if (dst == src) return rt_view_slice(s, dst, src, bounds, flags);
    int status = make_contiguous_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, true);
    if (!status) *src = (PackedSlice){0};
    return status;
}

static int make_strided_slice(State *s, PackedSlice *dst, Allocation *allocation, uint32_t offset,
                              uint32_t length, const int64_t *bounds, unsigned flags, int32_t stride, bool move) {
    SliceWindow window;
    Reason reason = strided_window(length, bounds[0], bounds[1], bounds[2], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) offset = slice_strided_offset(offset, window.first, stride);
    if (!move) retain_reference(allocation);
    release_packed_owner(dst->allocation);
    *dst = (PackedSlice){allocation, window.length, offset};
    return OK;
}

int rt_view_strided_packed(State *s, PackedSlice *dst, const PackedList *src, const int64_t *bounds, unsigned flags) {
    int32_t stride = (int32_t)element_bytes(element(instruction_type(flags)));
    return make_strided_slice(s, dst, src->allocation, 0, (uint32_t)src->length, bounds, flags, stride, false);
}

int rt_move_view_strided_packed(State *s, PackedSlice *dst, PackedList *src, const int64_t *bounds, unsigned flags) {
    int32_t stride = (int32_t)element_bytes(element(instruction_type(flags)));
    int status = make_strided_slice(s, dst, src->allocation, 0, (uint32_t)src->length, bounds, flags, stride, true);
    if (!status) *src = (PackedList){0};
    return status;
}

int rt_view_strided_slice(State *s, PackedSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    return make_strided_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, stride, false);
}

int rt_move_view_strided_slice(State *s, PackedSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags, int32_t stride) {
    if (dst == src) return rt_view_strided_slice(s, dst, src, bounds, flags, stride);
    int status = make_strided_slice(s, dst, src->allocation, src->offset, src->length, bounds, flags, stride, true);
    if (!status) *src = (PackedSlice){0};
    return status;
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

int rt_new_slice(State *s, PackedSlice *dst, unsigned info) {
    size_t capacity = list_reserve(info), width = element_bytes(element(instruction_type(info)));
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *owner = capacity ? acquire(s, capacity * width) : NULL;
    if (capacity && !owner) return failure(s, E_MEMORY);
    release_packed_owner(dst->allocation);
    *dst = (PackedSlice){.allocation = owner};
    return OK;
}

int rt_new_dynamic_slice(State *s, DynamicSlice *dst, unsigned info) {
    size_t capacity = list_reserve(info), width = element_bytes(element(instruction_type(info)));
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *owner = capacity ? acquire(s, capacity * width) : NULL;
    if (capacity && !owner) return failure(s, E_MEMORY);
    release_packed_owner(dst->allocation);
    *dst = (DynamicSlice){.allocation = owner, .stride = (int32_t)width};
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

static size_t packed_capacity(size_t length, size_t extra, size_t width, size_t available) {
    size_t needed = length + extra;
    size_t capacity = extra && needed < 2 * length ? 2 * length : needed;
    if (capacity > MAX_LENGTH || block_bytes(capacity * width) > available) capacity = needed;
    return capacity;
}

static int packed_room(State *s, Allocation **home, size_t length, size_t offset,
                       size_t extra, size_t width) {
    size_t needed = length + extra;
    if (needed > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *owner = *home;
    bool exclusive = owner && !offset && exclusive_owner(owner);
    if (exclusive && needed * width <= payload_bytes(owner)) return OK;
    if (!needed) return OK;
    size_t available = available_heap(s);
    bool remap = !s->region && exclusive && direct_block(owner);
    if (remap) available += allocated_bytes(owner);
    size_t capacity = packed_capacity(length, extra, width, available);
    if (remap) {
        Allocation *grown = grow_direct(s, owner, capacity * width);
        if (!grown) return failure(s, E_MEMORY);
        *home = grown;
        return OK;
    }
    Allocation *fresh = acquire(s, capacity * width);
    if (!fresh) return failure(s, E_MEMORY);
    if (length) move_bytes(fresh->data, owner->data + offset, length * width);
    release_packed_owner(owner);
    *home = fresh;
    return OK;
}

int rt_clone_slice(State *s, PackedSlice *dst, const PackedSlice *src, Type type) {
    size_t length = src->length, width = element_bytes(element(type));
    Allocation *owner = length ? acquire(s, length * width) : NULL;
    if (length && !owner) return failure(s, E_MEMORY);
    if (length) move_bytes(owner->data, src->allocation->data + src->offset, length * width);
    release_packed_owner(dst->allocation);
    *dst = (PackedSlice){.allocation = owner, .length = (uint32_t)length};
    return OK;
}

int rt_push_slice(State *s, PackedSlice *slice, uint64_t bits, Type type) {
    Type item = element(type);
    size_t width = element_bytes(item);
    if (packed_room(s, &slice->allocation, slice->length, slice->offset, 1, width)) return ERROR;
    slice->offset = 0;
    store_scalar_cell(slice->allocation->data + (size_t)slice->length * width, bits, item);
    ++slice->length;
    return OK;
}

int rt_set_slice(State *s, PackedSlice *slice, uint64_t bits, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? slice->length : 0));
    if (pos < 0 || (size_t)pos >= slice->length) return failure(s, P_INDEX);
    Type item = element(instruction_type(flags));
    size_t width = element_bytes(item);
    if (packed_room(s, &slice->allocation, slice->length, slice->offset, 0, width)) return ERROR;
    slice->offset = 0;
    store_scalar_cell(slice->allocation->data + (size_t)pos * width, bits, item);
    return OK;
}

static void copy_scalar_span(unsigned char *out, const unsigned char *p, size_t length, size_t width, int32_t stride) {
    if (stride == (int32_t)width) move_bytes(out, p, length * width);
    else for (size_t j = 0; j < length; ++j)
        move_bytes(out + j * width, p + (int64_t)j * stride, width);
}

static void copy_dynamic_elements(unsigned char *out, const DynamicSlice *src, size_t width) {
    if (src->length) copy_scalar_span(out, src->allocation->data + src->offset, src->length, width, src->stride);
}

int rt_clone_dynamic_slice(State *s, DynamicSlice *dst, const DynamicSlice *src, Type type) {
    size_t length = src->length, width = element_bytes(element(type));
    Allocation *owner = length ? acquire(s, length * width) : NULL;
    if (length && !owner) return failure(s, E_MEMORY);
    if (length) copy_dynamic_elements(owner->data, src, width);
    release_packed_owner(dst->allocation);
    *dst = (DynamicSlice){.allocation = owner, .length = (uint32_t)length, .stride = (int32_t)width};
    return OK;
}

static int dynamic_room(State *s, DynamicSlice *slice, size_t extra, size_t width) {
    if (slice->stride == (int32_t)width) {
        if (packed_room(s, &slice->allocation, slice->length, slice->offset, extra, width)) return ERROR;
        slice->offset = 0;
        return OK;
    }
    size_t needed = (size_t)slice->length + extra;
    if (needed > MAX_LENGTH) return failure(s, E_MEMORY);
    if (!needed) return OK;
    size_t capacity = packed_capacity(slice->length, extra, width, available_heap(s));
    Allocation *fresh = acquire(s, capacity * width);
    if (!fresh) return failure(s, E_MEMORY);
    copy_dynamic_elements(fresh->data, slice, width);
    release_packed_owner(slice->allocation);
    slice->allocation = fresh;
    slice->offset = 0;
    slice->stride = (int32_t)width;
    return OK;
}

int rt_push_dynamic_slice(State *s, DynamicSlice *slice, uint64_t bits, Type type) {
    Type item = element(type);
    size_t width = element_bytes(item);
    if (dynamic_room(s, slice, 1, width)) return ERROR;
    store_scalar_cell(slice->allocation->data + (size_t)slice->length * width, bits, item);
    ++slice->length;
    return OK;
}

int rt_set_dynamic_slice(State *s, DynamicSlice *slice, uint64_t bits, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? slice->length : 0));
    if (pos < 0 || (size_t)pos >= slice->length) return failure(s, P_INDEX);
    Type item = element(instruction_type(flags));
    size_t width = element_bytes(item);
    if (dynamic_room(s, slice, 0, width)) return ERROR;
    store_scalar_cell(slice->allocation->data + (size_t)pos * width, bits, item);
    return OK;
}

int rt_push_packed(State *s, PackedList *list, uint64_t bits, Type type) {
    Type item = element(type);
    size_t width = element_bytes(item);
    if (packed_room(s, &list->allocation, list->length, 0, 1, width)) return ERROR;
    store_scalar_cell(list->allocation->data + list->length * width, bits, item);
    ++list->length;
    return OK;
}

int rt_set_packed(State *s, PackedList *list, uint64_t bits, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    Type item = element(instruction_type(flags));
    size_t width = element_bytes(item);
    if (packed_room(s, &list->allocation, list->length, 0, 0, width)) return ERROR;
    store_scalar_cell(list->allocation->data + (size_t)pos * width, bits, item);
    return OK;
}


#define PACKED_SEARCH(name, item) \
int64_t rt_index_packed_##name(State *s, const unsigned char *p, size_t length, uint64_t needle) { \
    (void)s; \
    return scalar_index(p, length, needle, (int32_t)element_bytes(item), item); \
} \
int64_t rt_index_strided_##name(State *s, const unsigned char *p, size_t length, uint64_t needle, int32_t stride) { \
    (void)s; \
    return scalar_index(p, length, needle, stride, item); \
} \
uint64_t rt_count_packed_##name(State *s, const unsigned char *p, size_t length, uint64_t needle) { \
    (void)s; \
    return scalar_count(p, length, needle, (int32_t)element_bytes(item), item); \
} \
uint64_t rt_count_strided_##name(State *s, const unsigned char *p, size_t length, uint64_t needle, int32_t stride) { \
    (void)s; \
    return scalar_count(p, length, needle, stride, item); \
}

PACKED_SEARCH(bool, BOOL)
PACKED_SEARCH(i8, I8)
PACKED_SEARCH(u8, U8)
PACKED_SEARCH(i16, I16)
PACKED_SEARCH(u16, U16)
PACKED_SEARCH(i32, I32)
PACKED_SEARCH(u32, U32)
PACKED_SEARCH(i64, I64)
PACKED_SEARCH(u64, U64)
PACKED_SEARCH(f32, F32)
PACKED_SEARCH(f64, F64)

#define PACKED_EXTREME(name, item) \
ScalarNumber rt_extreme_packed_##name(State *s, const unsigned char *p, size_t length, bool maximum) { \
    if (!length) { \
        failure(s, R_ABSENT); \
        return (ScalarNumber){.reason = R_ABSENT}; \
    } \
    return (ScalarNumber){.bits = scalar_extreme(p, length, (int32_t)element_bytes(item), item, maximum)}; \
} \
ScalarNumber rt_extreme_strided_##name(State *s, const unsigned char *p, size_t length, bool maximum, int32_t stride) { \
    if (!length) { \
        failure(s, R_ABSENT); \
        return (ScalarNumber){.reason = R_ABSENT}; \
    } \
    return (ScalarNumber){.bits = scalar_extreme(p, length, stride, item, maximum)}; \
}

PACKED_EXTREME(i8, I8)
PACKED_EXTREME(u8, U8)
PACKED_EXTREME(i16, I16)
PACKED_EXTREME(u16, U16)
PACKED_EXTREME(i32, I32)
PACKED_EXTREME(u32, U32)
PACKED_EXTREME(i64, I64)
PACKED_EXTREME(u64, U64)
PACKED_EXTREME(f32, F32)
PACKED_EXTREME(f64, F64)

static int packed_mutation_room(State *s, PackedList *list, size_t extra, size_t width) {
    return packed_room(s, &list->allocation, list->length, 0, extra, width);
}

static int slice_mutation_room(State *s, PackedSlice *slice, size_t extra, size_t width) {
    if (packed_room(s, &slice->allocation, slice->length, slice->offset, extra, width)) return ERROR;
    slice->offset = 0;
    return OK;
}

#define REVERSE_CELLS(Lane) do { \
    for (size_t i = 0; i < length / 2; ++i) { \
        unsigned char *first = data + i * sizeof(Lane), *last = data + (length - 1 - i) * sizeof(Lane); \
        Lane a, b; \
        __builtin_memcpy(&a, first, sizeof(a)); \
        __builtin_memcpy(&b, last, sizeof(b)); \
        __builtin_memcpy(first, &b, sizeof(b)); \
        __builtin_memcpy(last, &a, sizeof(a)); \
    } \
} while (0)

static void reverse_scalar_cells(unsigned char *data, size_t length, size_t width) {
    switch (width) {
    case 1: REVERSE_CELLS(uint8_t); break;
    case 2: REVERSE_CELLS(uint16_t); break;
    case 4: REVERSE_CELLS(uint32_t); break;
    case 8: REVERSE_CELLS(uint64_t); break;
    default: __builtin_unreachable();
    }
}

#undef REVERSE_CELLS

static ScalarNumber scalar_mutation_failure(State *s, Reason reason) {
    failure(s, reason);
    return (ScalarNumber){.reason = reason};
}

#define PACKED_MUTATIONS(name, Home, room) \
int rt_insert_##name(State *s, Home *home, uint64_t index, uint64_t bits, unsigned flags) { \
    uint32_t pos; \
    if (!scalar_mutation_index((uint32_t)home->length, index, flags & RELATIVE, true, &pos)) return failure(s, P_INDEX); \
    Type item = element(instruction_type(flags)); \
    size_t width = element_bytes(item); \
    if (room(s, home, 1, width)) return ERROR; \
    unsigned char *start = home->allocation->data + (size_t)pos * width; \
    __builtin_memmove(start + width, start, ((size_t)home->length - (size_t)pos) * width); \
    store_scalar_cell(start, bits, item); \
    ++home->length; \
    return OK; \
} \
ScalarNumber rt_remove_##name(State *s, Home *home, uint64_t index, unsigned flags) { \
    uint32_t pos; \
    if (!scalar_mutation_index((uint32_t)home->length, index, flags & RELATIVE, false, &pos)) \
        return scalar_mutation_failure(s, P_INDEX); \
    Type item = element(instruction_type(flags)); \
    size_t width = element_bytes(item); \
    if (room(s, home, 0, width)) return (ScalarNumber){.reason = E_MEMORY}; \
    unsigned char *start = home->allocation->data + (size_t)pos * width; \
    uint64_t bits = scalar_cell_bits(start, item); \
    --home->length; \
    __builtin_memmove(start, start + width, ((size_t)home->length - (size_t)pos) * width); \
    return (ScalarNumber){.bits = bits}; \
} \
ScalarNumber rt_pop_##name(State *s, Home *home, Type type) { \
    if (!home->length) return scalar_mutation_failure(s, P_INDEX); \
    Type item = element(type); \
    size_t width = element_bytes(item); \
    if (room(s, home, 0, width)) return (ScalarNumber){.reason = E_MEMORY}; \
    --home->length; \
    return (ScalarNumber){.bits = scalar_cell_bits(home->allocation->data + (size_t)home->length * width, item)}; \
} \
int rt_reverse_##name(State *s, Home *home, Type type) { \
    if (home->length < 2) return OK; \
    size_t width = element_bytes(element(type)); \
    if (room(s, home, 0, width)) return ERROR; \
    reverse_scalar_cells(home->allocation->data, home->length, width); \
    return OK; \
}

PACKED_MUTATIONS(packed, PackedList, packed_mutation_room)
PACKED_MUTATIONS(slice, PackedSlice, slice_mutation_room)
PACKED_MUTATIONS(dynamic_slice, DynamicSlice, dynamic_room)

#define PACKED_EXTRA(name, Home, room) \
int rt_extend_##name##_list(State *s, Home *home, const PackedList *source, Type type) { \
    size_t count = source->length; \
    if (!count) return OK; \
    size_t width = element_bytes(element(type)); \
    if (room(s, home, count, width)) return ERROR; \
    move_bytes(home->allocation->data + (size_t)home->length * width, source->allocation->data, count * width); \
    home->length += count; \
    return OK; \
} \
int rt_extend_##name##_view(State *s, Home *home, const void *source, Type type, int32_t stride) { \
    PackedSlice view; \
    __builtin_memcpy(&view, source, sizeof(view)); \
    size_t count = view.length; \
    if (!count) return OK; \
    size_t width = element_bytes(element(type)); \
    if (room(s, home, count, width)) return ERROR; \
    if (source == (const void *)home) { \
        __builtin_memcpy(&view, source, sizeof(view)); \
        stride = (int32_t)width; \
    } \
    copy_scalar_span(home->allocation->data + (size_t)home->length * width, \
                     view.allocation->data + view.offset, count, width, stride); \
    home->length += count; \
    return OK; \
}

PACKED_EXTRA(packed, PackedList, packed_mutation_room)
PACKED_EXTRA(slice, PackedSlice, slice_mutation_room)
PACKED_EXTRA(dynamic_slice, DynamicSlice, dynamic_room)

#define PACKED_SORT(name, Home, room, lane, width) \
int rt_sort_##name##lane(State *s, Home *home, Type type) { \
    if (home->length < 2) return OK; \
    if (room(s, home, 0, width)) return ERROR; \
    sort_cells##lane(s, home->allocation->data, home->length, element(type)); \
    return OK; \
}

#define PACKED_SORT_WIDTHS(name, Home, room) \
PACKED_SORT(name, Home, room, 8, 1) \
PACKED_SORT(name, Home, room, 16, 2) \
PACKED_SORT(name, Home, room, 32, 4) \
PACKED_SORT(name, Home, room, 64, 8)

PACKED_SORT_WIDTHS(packed, PackedList, packed_mutation_room)
PACKED_SORT_WIDTHS(slice, PackedSlice, slice_mutation_room)
PACKED_SORT_WIDTHS(dynamic_slice, DynamicSlice, dynamic_room)

typedef struct {
    const unsigned char *data;
    size_t length;
} CellSpan;

static inline CellSpan list_cells(const PackedList *list) {
    return (CellSpan){packed_data(list), list->length};
}

static inline CellSpan view_cells(const void *source) {
    PackedSlice view;
    __builtin_memcpy(&view, source, sizeof(view));
    return (CellSpan){view.allocation ? view.allocation->data + view.offset : NULL, view.length};
}

#define PACKED_COMPARE(name, item) \
uint64_t rt_compare_pp_##name(State *s, const PackedList *a, const PackedList *b, unsigned op) { \
    (void)s; \
    CellSpan left = list_cells(a), right = list_cells(b); \
    int32_t width = (int32_t)element_bytes(item); \
    return relation((Operator)op, scalar_span_order(left.data, left.length, width, right.data, right.length, width, item)); \
} \
uint64_t rt_compare_pv_##name(State *s, const PackedList *a, const void *b, int32_t sb, unsigned op) { \
    (void)s; \
    CellSpan left = list_cells(a), right = view_cells(b); \
    return relation((Operator)op, scalar_span_order(left.data, left.length, (int32_t)element_bytes(item), \
                                                   right.data, right.length, sb, item)); \
} \
uint64_t rt_compare_vp_##name(State *s, const void *a, const PackedList *b, int32_t sa, unsigned op) { \
    (void)s; \
    CellSpan left = view_cells(a), right = list_cells(b); \
    return relation((Operator)op, scalar_span_order(left.data, left.length, sa, \
                                                   right.data, right.length, (int32_t)element_bytes(item), item)); \
} \
uint64_t rt_compare_vv_##name(State *s, const void *a, const void *b, int32_t sa, int32_t sb, unsigned op) { \
    (void)s; \
    CellSpan left = view_cells(a), right = view_cells(b); \
    return relation((Operator)op, scalar_span_order(left.data, left.length, sa, right.data, right.length, sb, item)); \
}

PACKED_COMPARE(bool, BOOL)
PACKED_COMPARE(i8, I8)
PACKED_COMPARE(u8, U8)
PACKED_COMPARE(i16, I16)
PACKED_COMPARE(u16, U16)
PACKED_COMPARE(i32, I32)
PACKED_COMPARE(u32, U32)
PACKED_COMPARE(i64, I64)
PACKED_COMPARE(u64, U64)
PACKED_COMPARE(f32, F32)
PACKED_COMPARE(f64, F64)
