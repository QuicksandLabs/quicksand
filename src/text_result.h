#ifndef QS_TEXT_RESULT_H
#define QS_TEXT_RESULT_H

#include <stdbool.h>

enum { RESULT_STATIC = 1, RESULT_OWNED = 2, RESULT_GROW = 4, RESULT_SLICE = 8 };

static inline unsigned result_storage_kind(unsigned kinds, bool blocked) {
    if (blocked) return 0;
    unsigned storage = kinds & (RESULT_STATIC | RESULT_OWNED | RESULT_SLICE);
    if ((kinds & RESULT_GROW) && storage != RESULT_OWNED) return 0;
    return storage == RESULT_STATIC || storage == RESULT_OWNED || storage == RESULT_SLICE ? storage : 0;
}

static inline unsigned merge_result_kind(unsigned previous, unsigned next) {
    return !previous || previous == next ? next : 0;
}

#endif
