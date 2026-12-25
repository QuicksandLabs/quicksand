#include "borrowed_layout.h"
#include <assert.h>

#ifndef WINDOW_LIMIT
#define WINDOW_LIMIT 8
#endif

extern uint32_t nondet_uint32_t(void);
extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);

int main(void) {
    // Model the absolute window's emitted clamp/subtract/address
    // sequence over the full representable nonnegative endpoint domain.
    // Compare its offset and count with the production checked helper.
    uint32_t full_length = nondet_uint32_t();
    uint64_t full_lo = nondet_uint64_t() & INT64_MAX;
    uint64_t full_hi = nondet_uint64_t() & INT64_MAX;
    unsigned absolute = nondet_unsigned() & (OMIT_START | OMIT_END);
    int32_t full_width = (int32_t)(1u << (nondet_unsigned() & 3));
    BorrowedWindow checked;
    assert(borrowed_contiguous_window(full_length, (int64_t)full_lo, (int64_t)full_hi,
                                      absolute, full_width, &checked) == R_OK);
    uint64_t first = absolute & OMIT_START ? 0 : full_lo < full_length ? full_lo : full_length;
    uint64_t end = absolute & OMIT_END ? full_length : full_hi < full_length ? full_hi : full_length;
    uint64_t count = end > first ? end - first : 0;
    uint64_t offset = count ? first * (unsigned)full_width : 0;
    assert(count == checked.length && offset == (uint64_t)checked.offset);
    assert(offset <= (uint64_t)full_length * (unsigned)full_width);
    assert(count * (unsigned)full_width <= (uint64_t)full_length * (unsigned)full_width - offset);

    // Establish that the interval projection contains every successful
    // contiguous-window length, including relative and omitted endpoints.
    uint32_t minimum_length = nondet_uint32_t(), maximum_length = nondet_uint32_t();
    uint32_t actual_length = nondet_uint32_t();
    int64_t minimum_start = (int8_t)nondet_uint32_t(), maximum_start = (int8_t)nondet_uint32_t();
    int64_t minimum_end = (int8_t)nondet_uint32_t(), maximum_end = (int8_t)nondet_uint32_t();
    int64_t actual_start = (int8_t)nondet_uint32_t(), actual_end = (int8_t)nondet_uint32_t();
    unsigned range_flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END);
    if (minimum_length <= actual_length && actual_length <= maximum_length &&
        minimum_start <= actual_start && actual_start <= maximum_start &&
        minimum_end <= actual_end && actual_end <= maximum_end) {
        SliceExtent extent = contiguous_window_extent(minimum_length, maximum_length,
            minimum_start, maximum_start, minimum_end, maximum_end, range_flags);
        SliceWindow actual;
        if (contiguous_window(actual_length, actual_start, actual_end, range_flags, &actual) == R_OK) {
            assert(extent.minimum <= actual.length && actual.length <= extent.maximum);
            if (minimum_length == maximum_length && minimum_start == maximum_start && minimum_end == maximum_end)
                assert(extent.minimum == actual.length && extent.maximum == actual.length);
        }
    }

    uint32_t length = nondet_uint32_t() & (2 * WINDOW_LIMIT - 1);
    if (length > WINDOW_LIMIT) return 0;
    int64_t lo = (int8_t)nondet_uint32_t(), hi = (int8_t)nondet_uint32_t();
    if (lo < -WINDOW_LIMIT - 2 || lo > WINDOW_LIMIT + 2 ||
        hi < -WINDOW_LIMIT - 2 || hi > WINDOW_LIMIT + 2) return 0;
    unsigned flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END);
    int32_t width = (int32_t)(1u << (nondet_unsigned() & 3));
    BorrowedWindow initial = {INT64_MAX, SIZE_MAX}, projected = initial;
    SliceWindow logical;
    Reason reason = contiguous_window(length, lo, hi, flags, &logical);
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
