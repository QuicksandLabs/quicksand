#ifndef QS_PARALLEL_PACKET_LAYOUT_H
#define QS_PARALLEL_PACKET_LAYOUT_H

#include "parallel.h"

/* The launch packet excludes the output. Every reduction worker
 * receives its own zero accumulator in one extra word; disjoint list
 * writers receive the caller's mutable pointer/count in two words. */
enum { PAR_WORD_ARGUMENTS = 2 * PAR_ARGUMENTS };

static inline bool parallel_word_packet_inputs(unsigned inputs, unsigned outputs) {
    return outputs <= 2 && inputs >= 2 && inputs <= (unsigned)PAR_WORD_ARGUMENTS - outputs;
}

/* The partition chooses span > bias and ceil((length + bias) / span)
 * chunks. This shared native/legacy extent uses only those relative
 * positions; the caller adds the offset to its (possibly signed)
 * machine-word counter using the counter's ordinary representation. */
static inline uint64_t parallel_chunk_extent(uint64_t length, uint64_t span,
                                             uint64_t bias, uint64_t part, uint64_t *offset) {
    *offset = part ? part * span - bias : 0;
    uint64_t size = part ? span : span - bias;
    return size > length - *offset ? length - *offset : size;
}

#endif
