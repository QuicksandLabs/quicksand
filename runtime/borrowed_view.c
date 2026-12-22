#include "runtime.h"
#include "borrowed_layout.h"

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
