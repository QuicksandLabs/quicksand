#include "runtime.h"
#include "borrowed_layout.h"

static inline __attribute__((always_inline)) int owned_text_window(State *s, PackedSlice *dst, Allocation *owner, uint32_t offset, uint32_t length,
                             const int64_t *bounds, unsigned flags, bool transfer, bool same) {
    const unsigned char *data = owner ? owner->data + offset : NULL;
    SliceWindow window;
    Reason reason = borrowed_text_window(data, length, bounds[0], bounds[1], bounds[2], flags,
                                          unqualified(flags & 255) == UTF8, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.length) offset = slice_byte_offset(offset, window.first, 1);
    if (!same) {
        if (!transfer) retain_reference(owner);
        rt_drop_slice(dst);
    }
    *dst = (PackedSlice){owner, window.length, offset};
    return OK;
}

int rt_view_text_owned_whole(State *s, PackedSlice *dst, unsigned char *header, const int64_t *bounds, unsigned flags) {
    return owned_text_window(s, dst, whole_text_owner(header), TEXT_PREFIX, (uint32_t)whole_text_length(header),
                             bounds, flags, false, false);
}

int rt_move_view_text_owned_whole(State *s, PackedSlice *dst, unsigned char **src, const int64_t *bounds, unsigned flags) {
    int status = owned_text_window(s, dst, whole_text_owner(*src), TEXT_PREFIX, (uint32_t)whole_text_length(*src),
                                   bounds, flags, true, false);
    if (status == OK) *src = NULL;
    return status;
}

int rt_view_text_owned_slice(State *s, PackedSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags) {
    return owned_text_window(s, dst, src->allocation, src->offset, src->length, bounds, flags, false, dst == src);
}

int rt_move_view_text_owned_slice(State *s, PackedSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags) {
    if (dst == src) return rt_view_text_owned_slice(s, dst, src, bounds, flags);
    int status = owned_text_window(s, dst, src->allocation, src->offset, src->length, bounds, flags, true, false);
    if (status == OK) *src = (PackedSlice){0};
    return status;
}

