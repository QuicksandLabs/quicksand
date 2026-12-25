#ifndef QS_REST_PACK_LAYOUT_H
#define QS_REST_PACK_LAYOUT_H

#include "types.h"

/* A bounded mixed scalar packet contains only element payload followed by
 * two saved machine words. The pointer/count itself is in the caller frame.
 * Allocation and code emission use the same checked byte calculation. */
static inline bool mixed_rest_pack_bytes(size_t capacity, size_t width, size_t *saved, size_t *bytes) {
    if ((width != 1 && width != 2 && width != 4 && width != 8) ||
        capacity > (MAX_STACK - 16) / width) return false;
    *saved = (capacity * width + 7) & ~(size_t)7;
    *bytes = (*saved + 16 + 15) & ~(size_t)15;
    return *bytes <= MAX_STACK;
}

// A local borrowed result has one stack-packet formation, followed by
// its call and all result reads. Entry may reach the formation but may
// not jump past it. An edge inside this interval may leave it forward;
// it may not cross a formation again before the result's final read.
static inline bool rest_result_edge_safe(size_t producer, size_t last, size_t at, size_t target) {
    return !(target > producer && target <= last) &&
           !(at >= producer && at <= last && target <= producer);
}

#endif
