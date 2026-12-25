#include "parallel_packet_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern uint64_t nondet_uint64_t(void);

static void paired_captures(void) {
    unsigned logical = nondet_unsigned() & 127;
    unsigned outputs = nondet_unsigned() & 3;
    if (outputs > 2 || logical < 2 || logical > (unsigned)PAR_ARGUMENTS - (outputs != 0)) return;
    uint64_t pairs = nondet_uint64_t() & ~UINT64_C(3);
    size_t words = typed_argument_packet_word(pairs, logical);
    assert(words >= logical);
    assert(words <= 2u * logical - 2);
    assert(parallel_word_packet_inputs((unsigned)words, outputs));
    assert(words + outputs <= PAR_WORD_ARGUMENTS);
    unsigned field = nondet_unsigned() & 63;
    if (field < logical) {
        size_t offset = typed_argument_packet_word(pairs, field);
        size_t width = 1 + ((pairs >> field) & 1);
        assert(offset + width <= words);
        assert(offset + width == typed_argument_packet_word(pairs, field + 1));
    }
}

int main(void) {
    paired_captures();
    unsigned inputs = nondet_unsigned();
    unsigned outputs = nondet_unsigned();
    bool valid = parallel_word_packet_inputs(inputs, outputs);
    if (valid) {
        assert(inputs >= 2 && outputs <= 2);
        assert(inputs + outputs <= PAR_WORD_ARGUMENTS);
        if (outputs) assert(inputs < PAR_WORD_ARGUMENTS);
    } else assert(outputs > 2 || inputs < 2 || inputs > (unsigned)PAR_WORD_ARGUMENTS - outputs);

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
