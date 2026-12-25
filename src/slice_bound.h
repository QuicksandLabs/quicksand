#ifndef QS_SLICE_BOUND_H
#define QS_SLICE_BOUND_H

#include "slice_layout.h"

/* Heap analysis knows an upper bound on the source length and optionally
 * absolute endpoint bounds. Relative endpoints conservatively use the
 * whole source. A failed checked window never allocates. */
static inline uint32_t scalar_snapshot_upper(uint32_t source_upper,
        uint32_t start_lower, bool known_start, uint32_t end_upper, bool known_end,
        unsigned flags) {
    uint32_t end=source_upper;
    if (known_end && !(flags&(OMIT_END|REL_END)) && end_upper<end) end=end_upper;
    uint32_t start=known_start && !(flags&(OMIT_START|RELATIVE)) ? start_lower : 0;
    return end>start ? end-start : 0;
}

#endif
