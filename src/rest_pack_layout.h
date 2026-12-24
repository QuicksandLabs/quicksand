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

#endif
