#include "borrowed_layout.h"
#include <assert.h>

#ifndef WINDOW_LIMIT
#define WINDOW_LIMIT 8
#endif

extern uint32_t nondet_uint32_t(void);
extern unsigned nondet_unsigned(void);

int main(void) {
    uint32_t length = nondet_uint32_t() & (2 * WINDOW_LIMIT - 1);
    if (length > WINDOW_LIMIT) return 0;
    int64_t lo = (int8_t)nondet_uint32_t(), hi = (int8_t)nondet_uint32_t(), step = (int8_t)nondet_uint32_t();
    if (lo < -WINDOW_LIMIT - 2 || lo > WINDOW_LIMIT + 2 ||
        hi < -WINDOW_LIMIT - 2 || hi > WINDOW_LIMIT + 2 ||
        step < -WINDOW_LIMIT - 2 || step > WINDOW_LIMIT + 2) return 0;
    unsigned flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END | REL_STEP);
    int32_t stride = (int8_t)nondet_uint32_t();
    if (!stride || stride < -8 || stride > 8) return 0;
    bool dynamic = (nondet_unsigned() & 1) != 0;
    BorrowedWindow initial = {INT64_MAX, UINT64_MAX}, projected = initial;
    SliceWindow logical;
    Reason reason = strided_window(length, lo, hi, step, flags, &logical);
    assert(borrowed_window(length, lo, hi, step, flags, stride, dynamic, &projected) == reason);
    if (reason != R_OK) {
        assert(projected.offset == initial.offset && projected.length_stride == initial.length_stride);
        return 0;
    }
    if (step == 1 && !dynamic) {
        BorrowedWindow unit = initial;
        assert(borrowed_unit_window(length, lo, hi, step, flags, stride, &unit) == R_OK);
        assert(unit.offset == projected.offset && unit.length_stride == projected.length_stride);
    }
    uint32_t count = (uint32_t)projected.length_stride;
    assert(count == logical.length);
    assert(projected.offset == (count ? (int64_t)logical.first * stride : 0));
    int32_t composed = count > 1 ? (int32_t)(stride * step) : stride;
    if (dynamic) assert((int32_t)(uint32_t)(projected.length_stride >> 32) == composed);
    else assert(projected.length_stride == count);
    uint32_t index = nondet_uint32_t() & (2 * WINDOW_LIMIT - 1);
    if (index < count) {
        int64_t source = (int64_t)logical.first + (int64_t)index * step;
        assert(source >= 0 && source < length);
        assert(projected.offset + (int64_t)index * composed == source * stride);
    }
    return 0;
}
