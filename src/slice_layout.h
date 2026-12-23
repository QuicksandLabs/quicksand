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
