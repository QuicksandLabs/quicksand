#ifndef QS_VALUE_OWNER_PAIR_H
#define QS_VALUE_OWNER_PAIR_H

#include <stdbool.h>

/* A backward step on two potential aliases. SAME is a witnessed
 * common origin; DISTINCT means two slots still need tracing, not
 * that their storage is disjoint. KILLED ends this path at a fresh
 * definition or a destroyed binding. */
typedef enum { OWNER_PAIR_DISTINCT, OWNER_PAIR_SAME, OWNER_PAIR_KILLED } OwnerPairStep;

static inline OwnerPairStep value_owner_pair_step(int *a, int *b, bool left, bool right,
                                                  bool copy_left, bool copy_right, int source) {
    if (*a == *b) return OWNER_PAIR_SAME;
    if ((left && !copy_left) || (right && !copy_right)) return OWNER_PAIR_KILLED;
    if (left) *a = source;
    if (right) *b = source;
    return *a == *b ? OWNER_PAIR_SAME : OWNER_PAIR_DISTINCT;
}

#endif
