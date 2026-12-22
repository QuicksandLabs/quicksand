#include "slice_layout.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
#ifndef SLICE_STRIDE
#define SLICE_STRIDE -8
#endif

int main(void) {
    uint32_t offset = nondet_uint32_t(), length = nondet_uint32_t(), index = nondet_uint32_t();
    const int32_t stride = SLICE_STRIDE;
    if (offset > MAX_HEAP || !length || length > MAX_LENGTH || index >= length) return 0;
    const uint32_t magnitude = stride < 0 ? (uint32_t)-stride : (uint32_t)stride;
    uint64_t last_distance = (uint64_t)(length - 1) * magnitude;
    uint64_t limit = stride < 0 ? offset : MAX_HEAP - offset;
    if (last_distance > limit) return 0;
    uint64_t distance = (uint64_t)index * magnitude;
    assert(distance <= last_distance);
    uint32_t expected = stride < 0 ? offset - (uint32_t)distance : offset + (uint32_t)distance;
    assert(expected <= MAX_HEAP);
    assert(slice_strided_offset(offset, index, stride) == expected);
    return 0;
}
