#include "slice_bound.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
extern int64_t nondet_int64_t(void);
extern unsigned nondet_unsigned(void);
#ifndef SLICE_WIDTH
#define SLICE_WIDTH 0
#endif
_Static_assert(SLICE_WIDTH == 0 || SLICE_WIDTH == 1 || SLICE_WIDTH == 2 ||
               SLICE_WIDTH == 4 || SLICE_WIDTH == 8, "window or scalar width");

int main(void) {
#if SLICE_WIDTH == 0
    uint32_t length = nondet_uint32_t();
    unsigned flags = nondet_unsigned();
    int64_t lo = nondet_int64_t(), hi = nondet_int64_t();
    const SliceWindow initial = {nondet_uint32_t(), nondet_uint32_t()};
    SliceWindow w = initial;
    Reason reason = contiguous_window(length, lo, hi, flags, &w);
    if ((lo < 0 && !(flags & RELATIVE)) || (hi < 0 && !(flags & REL_END)))
        assert(reason == P_INDEX);
    else assert(reason == R_OK);
    if (reason != R_OK) {
        assert(w.first == initial.first && w.length == initial.length);
        return 0;
    }
    assert(w.first <= length);
    assert(w.length <= length - w.first);
    uint32_t source_upper=nondet_uint32_t(), start_lower=nondet_uint32_t(), end_upper=nondet_uint32_t();
    bool known_start=(nondet_unsigned()&1)!=0, known_end=(nondet_unsigned()&1)!=0;
    if (length<=source_upper &&
        (!known_start || (flags&(OMIT_START|RELATIVE)) || (lo>=0 && (uint64_t)lo>=start_lower)) &&
        (!known_end || (flags&(OMIT_END|REL_END)) || (hi>=0 && (uint64_t)hi<=end_upper))) {
        uint32_t upper=scalar_snapshot_upper(source_upper,start_lower,known_start,end_upper,known_end,flags);
        assert(w.length<=upper && upper<=source_upper);
    }
#else
    uint32_t length = nondet_uint32_t(), offset = nondet_uint32_t();
    uint32_t first = nondet_uint32_t(), count = nondet_uint32_t();
    const unsigned width = SLICE_WIDTH;
    if (offset > MAX_HEAP || length > (MAX_HEAP - offset) / width ||
        first > length || count > length - first) return 0;
    if (count) {
        uint32_t start = slice_byte_offset(offset, first, width);
        assert(start >= offset && start <= MAX_HEAP);
        assert((uint64_t)start == (uint64_t)offset + (uint64_t)first * width);
        uint64_t end = (uint64_t)offset + (uint64_t)length * width;
        assert(end <= MAX_HEAP);
        assert((uint64_t)first + count <= length);
        uint32_t index = nondet_uint32_t();
        if (index < count) {
            uint64_t after = (uint64_t)first + index + 1;
            assert(after <= length);
            uint64_t access_end = (uint64_t)offset + after * width;
            assert(access_end <= end);
            assert((uint64_t)start + (uint64_t)index * width + width == access_end);
        }
    }
#endif
    return 0;
}
