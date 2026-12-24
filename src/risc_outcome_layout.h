#ifndef QS_RISC_OUTCOME_LAYOUT_H
#define QS_RISC_OUTCOME_LAYOUT_H

#include <stdbool.h>

enum { RISC_OUTCOME_WORDS = 5, RISC_OUTCOME_WORD_BYTES = 8 };

typedef struct {
    unsigned source, target, bytes;
} RiscOutcomePart;

static inline RiscOutcomePart risc_outcome_word_part(unsigned offset, unsigned bytes, unsigned word) {
    unsigned start = word * RISC_OUTCOME_WORD_BYTES;
    unsigned lo = offset > start ? offset : start;
    unsigned end = start + RISC_OUTCOME_WORD_BYTES;
    unsigned hi = offset + bytes < end ? offset + bytes : end;
    if (lo >= hi) return (RiscOutcomePart){0};
    return (RiscOutcomePart){lo - offset, lo - start, hi - lo};
}

static inline unsigned risc_outcome_memory_piece(unsigned offset, unsigned remaining) {
    unsigned width = RISC_OUTCOME_WORD_BYTES;
    while (width > remaining || offset % width) width /= 2;
    return width;
}

static inline bool risc_outcome_forward(unsigned active_bytes, unsigned result_bytes, bool local_catch) {
    return result_bytes && result_bytes >= active_bytes && !local_catch;
}

#endif
