#ifndef QS_FORMAT_LAYOUT_H
#define QS_FORMAT_LAYOUT_H

#include "heap_layout.h"
#include "types.h"

static inline bool format_scalar_list(Type type) {
    Type item=element(type);
    return (type&LIST) && list_depth(type)==1 &&
           (integer(item) || floating(item) || unqualified(item)==BOOL);
}

static inline unsigned format_part_words(Type type) {
    if (byte_string(type) || format_scalar_list(type)) return 2;
    return integer(type) || floating(type) || unqualified(type) == BOOL ? 1 : 0;
}

static inline bool format_length_step(size_t used, size_t limit, size_t bytes, size_t *next) {
    if (used > limit || bytes > limit - used) return false;
    *next = used + bytes;
    return true;
}

static inline bool format_fixed_capacity(unsigned blocks, size_t *capacity) {
    if (!blocks || blocks > MAX_STACK / 16) return false;
    *capacity = (size_t)blocks * 16 - TEXT_PREFIX - 1;
    return true;
}

#endif
