#include "runtime.h"
#include "borrowed_layout.h"

static inline __attribute__((always_inline)) int owned_wide_window(State *s, PackedSlice *dst, Allocation *owner, uint32_t offset, uint32_t length,
                             const int64_t *bounds, unsigned flags, bool transfer, bool same) {
    const unsigned char *data = owner ? owner->data + offset : NULL;
    SliceWindow window;
    Reason reason = borrowed_wide_window(data, length, bounds[0], bounds[1], bounds[2], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) offset = slice_byte_offset(offset, window.first, 2);
    if (!same) {
        if (!transfer) retain_reference(owner);
        rt_drop_slice(dst);
    }
    *dst = (PackedSlice){owner, window.length, offset};
    return OK;
}

int rt_view_text_owned_whole16(State *s, PackedSlice *dst, unsigned char *header, const int64_t *bounds, unsigned flags) {
    return owned_wide_window(s, dst, whole_text_owner(header), TEXT_PREFIX, (uint32_t)whole_text_length(header),
                             bounds, flags, false, false);
}

int rt_move_view_text_owned_whole16(State *s, PackedSlice *dst, unsigned char **src, const int64_t *bounds, unsigned flags) {
    int status = owned_wide_window(s, dst, whole_text_owner(*src), TEXT_PREFIX, (uint32_t)whole_text_length(*src),
                                   bounds, flags, true, false);
    if (status == OK) *src = NULL;
    return status;
}

int rt_view_text_owned_slice16(State *s, PackedSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags) {
    return owned_wide_window(s, dst, src->allocation, src->offset, src->length, bounds, flags, false, dst == src);
}

int rt_move_view_text_owned_slice16(State *s, PackedSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags) {
    if (dst == src) return rt_view_text_owned_slice16(s, dst, src, bounds, flags);
    int status = owned_wide_window(s, dst, src->allocation, src->offset, src->length, bounds, flags, true, false);
    if (status == OK) *src = (PackedSlice){0};
    return status;
}


int rt_view_text_span16(State *s, TextBytes *dst, const unsigned char *data, size_t length,
                        const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = borrowed_wide_window(data, (uint32_t)length, bounds[0], bounds[1], bounds[2], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) data += (size_t)window.first * 2;
    *dst = (TextBytes){(uintptr_t)data, window.length};
    return OK;
}
