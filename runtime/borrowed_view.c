#include "runtime.h"
#include "borrowed_layout.h"

static inline __attribute__((always_inline)) int view_contiguous(State *s, BorrowedSpan *dst, const BorrowedSpan *src,
                                                                 const int64_t *bounds, unsigned flags, unsigned width) {
    BorrowedWindow window;
    Reason reason = borrowed_contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, width, &window);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->data;
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length};
    return OK;
}

#define BORROWED_WIDTH(width) \
int rt_view_borrowed_contiguous##width(State *s, BorrowedSpan *dst, const BorrowedSpan *src, const int64_t *bounds, unsigned flags) { \
    return view_contiguous(s, dst, src, bounds, flags, width); \
}
BORROWED_WIDTH(1)
BORROWED_WIDTH(2)
BORROWED_WIDTH(4)
BORROWED_WIDTH(8)
#undef BORROWED_WIDTH
