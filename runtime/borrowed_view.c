#include "runtime.h"
#include "borrowed_layout.h"

int rt_view_borrowed_contiguous(State *s, BorrowedSpan *dst, const BorrowedSpan *src,
                                const int64_t *bounds, unsigned flags) {
    BorrowedWindow window;
    Reason reason = borrowed_contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, (int32_t)element_bytes(element(instruction_type(flags))), &window);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->data;
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length};
    return OK;
}
