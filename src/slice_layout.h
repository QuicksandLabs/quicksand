#ifndef QS_SLICE_LAYOUT_H
#define QS_SLICE_LAYOUT_H

#include "heap_layout.h"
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
                                       unsigned flags, SliceWindow *out) {
    if ((lo < 0 && !(flags & RELATIVE)) || (hi < 0 && !(flags & REL_END))) return P_INDEX;
    uint32_t first = flags & OMIT_START ? 0 : contiguous_bound(lo, length, flags & RELATIVE);
    uint32_t end = flags & OMIT_END ? length : contiguous_bound(hi, length, flags & REL_END);
    *out = (SliceWindow){first, end > first ? end - first : 0};
    return R_OK;
}

/* Extrema of a contiguous window over inclusive length/endpoint intervals.
 * Clamping is monotone in both its inputs, even for relative endpoints.
 * Independent extrema conservatively cover any correlations. */
typedef struct { uint32_t minimum, maximum; } SliceExtent;

static inline SliceExtent contiguous_window_extent(uint32_t min_length, uint32_t max_length,
        int64_t min_start, int64_t max_start, int64_t min_end, int64_t max_end, unsigned flags) {
    uint32_t first_min = flags & OMIT_START ? 0 : contiguous_bound(min_start, min_length, flags & RELATIVE);
    uint32_t first_max = flags & OMIT_START ? 0 : contiguous_bound(max_start, max_length, flags & RELATIVE);
    uint32_t end_min = flags & OMIT_END ? min_length : contiguous_bound(min_end, min_length, flags & REL_END);
    uint32_t end_max = flags & OMIT_END ? max_length : contiguous_bound(max_end, max_length, flags & REL_END);
    return (SliceExtent){end_min > first_max ? end_min - first_max : 0,
                         end_max > first_min ? end_max - first_min : 0};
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

#endif
