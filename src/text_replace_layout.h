#ifndef QS_TEXT_REPLACE_LAYOUT_H
#define QS_TEXT_REPLACE_LAYOUT_H

#include "heap_layout.h"

/* Every unit count is bounded by MAX_LENGTH. Products and the sum below
   therefore fit in uint64_t even when compiling on a narrower host. */
static inline bool checked_replaced_length(size_t source, size_t needle, size_t replacement,
                                           size_t matches, size_t *result) {
    if (source > MAX_LENGTH || !needle || needle > MAX_LENGTH || replacement > MAX_LENGTH ||
        matches > MAX_LENGTH) return false;
    uint64_t removed = (uint64_t)matches * needle;
    if (removed > source) return false;
    uint64_t length = source - removed + (uint64_t)matches * replacement;
    if (length > MAX_LENGTH) return false;
    *result = (size_t)length;
    return true;
}
#endif
