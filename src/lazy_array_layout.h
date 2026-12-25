#ifndef QS_LAZY_ARRAY_LAYOUT_H
#define QS_LAZY_ARRAY_LAYOUT_H

#include "types.h"

typedef struct {
    size_t prefix, full, tail;
} LazyArrayLayout;

/* Discard only whole pages inside the scalar payload. Partial boundary
 * pages still require explicit zeroing and may contain unrelated data. */
static inline bool lazy_array_layout(uintptr_t address, size_t bytes, LazyArrayLayout *out) {
    if (bytes < 2 * STACK_GRANULE) return false;
    size_t mask = STACK_GRANULE - 1;
    size_t prefix = (STACK_GRANULE - (address & mask)) & mask;
    size_t full = (bytes - prefix) & ~mask;
    *out = (LazyArrayLayout){prefix, full, bytes - prefix - full};
    return true;
}

#endif
