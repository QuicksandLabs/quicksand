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
    int64_t lo = (int8_t)nondet_uint32_t(), hi = (int8_t)nondet_uint32_t();
    if (lo < -WINDOW_LIMIT - 2 || lo > WINDOW_LIMIT + 2 ||
        hi < -WINDOW_LIMIT - 2 || hi > WINDOW_LIMIT + 2) return 0;
    unsigned flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END);
    int32_t width = (int32_t)(1u << (nondet_unsigned() & 3));
    BorrowedWindow initial = {INT64_MAX, SIZE_MAX}, projected = initial;
    SliceWindow logical;
    Reason reason = contiguous_window(length, lo, hi, 1, flags, &logical);
    assert(borrowed_contiguous_window(length, lo, hi, flags, width, &projected) == reason);
    if (reason != R_OK) {
        assert(projected.offset == initial.offset && projected.length == initial.length);
        return 0;
    }
    assert(projected.length == logical.length);
    assert(projected.offset == (projected.length ? (int64_t)logical.first * width : 0));
    uint32_t index = nondet_uint32_t() & (2 * WINDOW_LIMIT - 1);
    if (index < projected.length) {
        uint32_t source = logical.first + index;
        assert(source < length);
        assert(projected.offset + (int64_t)index * width == (int64_t)source * width);
    }
    return 0;
}
