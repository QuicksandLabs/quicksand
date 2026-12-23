#ifndef QS_BORROWED_LAYOUT_H
#define QS_BORROWED_LAYOUT_H

#include "slice_layout.h"
#include "argument_layout.h"
#include "unicode.h"

typedef struct {
    int64_t offset;
    size_t length;
} BorrowedWindow;

static inline Reason borrowed_contiguous_window(uint32_t length, int64_t lo, int64_t hi,
                                                unsigned flags, int32_t width, BorrowedWindow *out) {
    SliceWindow window;
    Reason reason = contiguous_window(length, lo, hi, 1, flags, &window);
    if (reason != R_OK) return reason;
    *out = (BorrowedWindow){window.length ? (int64_t)window.first * width : 0, window.length};
    return R_OK;
}

static inline bool borrowed_text_boundary(const unsigned char *data, size_t length, size_t position) {
    return !position || position == length || (data[position] & 192) != 128;
}

static inline Reason borrowed_text_window(const unsigned char *data, uint32_t length, int64_t lo, int64_t hi,
                                          int64_t step, unsigned flags, bool utf8, SliceWindow *out) {
    SliceWindow window;
    Reason reason = contiguous_window(length, lo, hi, step, flags, &window);
    if (reason != R_OK) return reason;
    if (utf8) {
        uint32_t end = flags & OMIT_END ? length : contiguous_bound(hi, length, flags & REL_END);
        if (!borrowed_text_boundary(data, length, window.first) || !borrowed_text_boundary(data, length, end))
            return E_ENCODING;
    }
    *out = window;
    return R_OK;
}


static inline bool borrowed_wide_boundary(const unsigned char *data, size_t length, size_t position) {
    return !position || position == length || unit_kind(read_unit16(data + 2 * position)) != LOW_SURROGATE;
}

static inline Reason borrowed_wide_window(const unsigned char *data, uint32_t length, int64_t lo, int64_t hi,
                                          int64_t step, unsigned flags, SliceWindow *out) {
    SliceWindow window;
    Reason reason = contiguous_window(length, lo, hi, step, flags, &window);
    if (reason != R_OK) return reason;
    uint32_t end = flags & OMIT_END ? length : contiguous_bound(hi, length, flags & REL_END);
    if (!borrowed_wide_boundary(data, length, window.first) || !borrowed_wide_boundary(data, length, end))
        return E_ENCODING;
    *out = window;
    return R_OK;
}

#endif
