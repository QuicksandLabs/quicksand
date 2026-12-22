#ifndef QS_PRINCIPAL_SPREAD_H
#define QS_PRINCIPAL_SPREAD_H

#include <stdbool.h>

/* A single positional spread can be solved without guessing only when
   preceding arguments and known trailing arguments leave an exact arity.
   The caller separately checks defaults, other spreads and named arguments. */
static inline bool principal_spread_arity(unsigned visible, unsigned before, unsigned after,
                                          unsigned *count) {
    if (before > visible || after > visible - before) return false;
    *count = visible - before - after;
    return true;
}
#endif
