#ifndef QS_BORROWED_LAYOUT_H
#define QS_BORROWED_LAYOUT_H

#include "slice_layout.h"
#include "argument_layout.h"

typedef struct {
    int64_t offset;
    uint64_t length_stride;
} BorrowedWindow;
static inline Reason borrowed_unit_window(uint32_t length, int64_t lo, int64_t hi, int64_t step,
                                          unsigned flags, int32_t stride, BorrowedWindow *out) {
    SliceWindow window;
    Reason reason = contiguous_window(length, lo, hi, step, flags, &window);
    if (reason != R_OK) return reason;
    *out = (BorrowedWindow){window.length ? (int64_t)window.first * stride : 0, window.length};
    return R_OK;
}


static inline __attribute__((always_inline)) Reason borrowed_window(uint32_t length, int64_t lo, int64_t hi, int64_t step,
                                     unsigned flags, int32_t stride, bool dynamic, BorrowedWindow *out) {
    SliceWindow window;
    Reason reason = strided_window(length, lo, hi, step, flags, &window);
    if (reason != R_OK) return reason;
    uint64_t word = window.length;
    if (dynamic) {
        int32_t next;
        if (!checked_dynamic_stride(stride, step, window.length, &next)) return P_STRIDE;
        word = packet_span_word(window.length, next);
    }
    int64_t offset = window.length ? (int64_t)window.first * stride : 0;
    *out = (BorrowedWindow){offset, word};
    return R_OK;
}

#endif
