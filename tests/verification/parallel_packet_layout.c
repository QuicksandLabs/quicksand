#include "parallel_packet_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    unsigned inputs = nondet_unsigned();
    bool reduce = (nondet_unsigned() & 1) != 0;
    bool valid = parallel_scalar_packet_inputs(inputs, reduce);
    if (valid) {
        assert(inputs >= 2);
        assert(inputs + (unsigned)reduce <= PAR_ARGUMENTS);
        if (reduce) assert(inputs < PAR_ARGUMENTS);
    } else assert(inputs < 2 || inputs > (unsigned)PAR_ARGUMENTS - (unsigned)reduce);

    /* Bounded chunks: arbitrary nonzero extent and grain through 128,
       arbitrary alignment bias in a grain, every possible chunk. */
    uint64_t length = (nondet_unsigned() & 127) + 1;
    uint64_t span = (nondet_unsigned() & 127) + 1;
    uint64_t bias = nondet_unsigned() & 127;
    if (bias >= span) return 0;
    uint64_t chunks = (length + bias - 1) / span + 1;
    uint64_t part = nondet_unsigned() & 255;
    if (part >= chunks) return 0;
    uint64_t offset;
    uint64_t size = parallel_chunk_extent(length, span, bias, part, &offset);
    assert(offset < length);
    assert(size > 0 && size <= span && size <= length - offset);
    if (!part) assert(offset == 0 && size <= span - bias);
    if (part + 1 == chunks) assert(offset + size == length);
    else {
        uint64_t next_offset;
        uint64_t next_size = parallel_chunk_extent(length, span, bias, part + 1, &next_offset);
        assert(next_offset == offset + size);
        assert(next_size > 0 && next_size <= length - next_offset);
    }
}
