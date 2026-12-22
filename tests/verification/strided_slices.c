#include "slice_layout.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
extern int64_t nondet_int64_t(void);
extern unsigned nondet_unsigned(void);
#ifndef SLICE_STEP
#define SLICE_STEP 2
#endif

int main(void) {
    uint32_t length = nondet_uint32_t();
    int64_t lo = nondet_int64_t(), hi = nondet_int64_t();
    unsigned flags = nondet_unsigned();
    if (length > MAX_LENGTH) return 0;
    int64_t step = SLICE_STEP;
    const SliceWindow initial = {nondet_uint32_t(), nondet_uint32_t()};
    SliceWindow w = initial;
    Reason reason = strided_window(length, lo, hi, step, flags, &w);
    if (!step || (step < 0 && !(flags & REL_STEP))) assert(reason == P_STRIDE);
    else if ((lo < 0 && !(flags & RELATIVE)) || (hi < 0 && !(flags & REL_END))) assert(reason == P_INDEX);
    else assert(reason == R_OK);
    if (reason != R_OK) {
        assert(w.first == initial.first && w.length == initial.length);
        return 0;
    }
    assert(w.length <= length);
    if (w.length) {
        assert(w.first < length);
        uint64_t magnitude = step < 0 ? (uint64_t)-step : (uint64_t)step;
        uint64_t distance = (uint64_t)(w.length - 1) * magnitude;
        uint64_t limit = step < 0 ? w.first : length - 1 - w.first;
        assert(distance <= limit);
        uint32_t index = nondet_uint32_t();
        if (index < w.length) {
            uint64_t access = (uint64_t)index * magnitude;
            assert(access <= distance);
        }
    }
    return 0;
}
