#ifndef QS_SLICE_LAYOUT_H
#define QS_SLICE_LAYOUT_H

#include "heap_layout.h"
#include "argument_layout.h"
#include "types.h"

typedef struct {
    uint32_t first, length;
} SliceWindow;

static inline __attribute__((always_inline)) uint32_t contiguous_bound(int64_t bound, uint32_t length, bool relative) {
    if (relative) {
        if (bound < -(int64_t)length) return 0;
        if (bound >= 0) return length;
        return (uint32_t)((int64_t)length + bound);
    }
    if (bound < 0) return 0;
    return (uint64_t)bound >= length ? length : (uint32_t)bound;
}

static inline __attribute__((always_inline)) Reason contiguous_window(uint32_t length, int64_t lo, int64_t hi,
                                       int64_t step, unsigned flags, SliceWindow *out) {
    if (step != 1) return P_STRIDE;
    if ((lo < 0 && !(flags & RELATIVE)) || (hi < 0 && !(flags & REL_END))) return P_INDEX;
    uint32_t first = flags & OMIT_START ? 0 : contiguous_bound(lo, length, flags & RELATIVE);
    uint32_t end = flags & OMIT_END ? length : contiguous_bound(hi, length, flags & REL_END);
    *out = (SliceWindow){first, end > first ? end - first : 0};
    return R_OK;
}

static inline int64_t strided_bound(int64_t bound, uint32_t length, bool relative, bool reverse) {
    int64_t upper = (int64_t)length - reverse;
    if (relative) {
        if (bound < -(int64_t)length) return reverse ? -1 : 0;
        if (bound >= 0) return upper;
        bound += (int64_t)length;
    }
    if (bound < 0) return reverse ? -1 : 0;
    return (uint64_t)bound >= length ? upper : bound;
}

static inline __attribute__((always_inline)) Reason strided_window(uint32_t length, int64_t lo, int64_t hi,
                                    int64_t step, unsigned flags, SliceWindow *out) {
    if (step == 1) return contiguous_window(length, lo, hi, step, flags, out);
    if (!step || (step < 0 && !(flags & REL_STEP))) return P_STRIDE;
    if ((lo < 0 && !(flags & RELATIVE)) || (hi < 0 && !(flags & REL_END))) return P_INDEX;
    bool reverse = step < 0;
    int64_t first = flags & OMIT_START ? (reverse ? (int64_t)length - 1 : 0) :
                    strided_bound(lo, length, flags & RELATIVE, reverse);
    int64_t end = flags & OMIT_END ? (reverse ? -1 : (int64_t)length) :
                  strided_bound(hi, length, flags & REL_END, reverse);
    int64_t span = reverse ? first - end : end - first;
    uint64_t magnitude = reverse ? (uint64_t)(-(step + 1)) + 1 : (uint64_t)step;
    uint32_t count = span <= 0 ? 0 : (uint32_t)(1 + (uint64_t)(span - 1) / magnitude);
    *out = (SliceWindow){count ? (uint32_t)first : 0, count};
    return R_OK;
}

/*@ requires -MAX_HEAP <= stride <= MAX_HEAP;
    requires 0 <= (integer)offset + (integer)first * stride <= MAX_HEAP;
    assigns \nothing;
    ensures \result == (integer)offset + (integer)first * stride;
*/
static inline uint32_t slice_strided_offset(uint32_t offset, uint32_t first, int32_t stride) {
    return (uint32_t)((int64_t)offset + (int64_t)first * stride);
}

/*@ requires width == 1 || width == 2 || width == 4 || width == 8;
    requires offset <= MAX_HEAP;
    requires first * width <= MAX_HEAP - offset;
    assigns \nothing;
    ensures \result == offset + first * width;
*/
static inline uint32_t slice_byte_offset(uint32_t offset, uint32_t first, unsigned width) {
    return offset + first * width;
}

static inline bool checked_dynamic_stride(int32_t source, int64_t step, uint32_t count, int32_t *out) {
    if (!source || source < -(int32_t)MAX_HEAP || source > MAX_HEAP) return false;
    if (count <= 1) {
        *out = source;
        return true;
    }
    if (!step || step < -(int64_t)MAX_LENGTH || step > MAX_LENGTH) return false;
    int64_t product = (int64_t)source * step;
    if (product < -(int64_t)MAX_HEAP || product > MAX_HEAP) return false;
    *out = (int32_t)product;
    return true;
}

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
