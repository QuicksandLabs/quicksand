#include "runtime.h"
#include "borrowed_layout.h"

int rt_view_borrowed_contiguous(State *s, BorrowedSpan *dst, const BorrowedSpan *src,
                                const int64_t *bounds, unsigned flags, int32_t width) {
    BorrowedWindow window;
    Reason reason = borrowed_contiguous_window((uint32_t)src->length, bounds[0], bounds[1], flags, width, &window);
    if (reason != R_OK) return failure(s, reason);
    const unsigned char *data = src->data;
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length};
    return OK;
}

/* Local scalar-list snapshots borrow the exact source data span selected
 * by compilation. The source's owner is not consulted or retained. */
int rt_view_borrowed_words(State *s, BorrowedSpan *dst, const unsigned char *data, size_t length,
                           const int64_t *bounds, unsigned flags) {
    unsigned width = element_bytes(element(instruction_type(flags)));
    BorrowedWindow window;
    Reason reason = borrowed_contiguous_window((uint32_t)length, bounds[0], bounds[1], flags,
                                                (int32_t)width, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length};
    return OK;
}
