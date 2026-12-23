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
typedef enum { REST_REPLACE, REST_APPEND, REST_DUPLICATE, REST_LIMIT } RestSlotAction;

static inline RestSlotAction rest_slot_action(unsigned position, unsigned count, unsigned limit, bool from_spread) {
    if (position < count) return from_spread ? REST_REPLACE : REST_DUPLICATE;
    return position == count && count < limit ? REST_APPEND : REST_LIMIT;
}

static inline bool rest_tuple_accepts(unsigned count, bool supplied_names, bool keyword_rest) {
    return !count || supplied_names == keyword_rest;
}

#endif
