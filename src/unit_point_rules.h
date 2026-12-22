#ifndef QS_UNIT_POINT_RULES_H
#define QS_UNIT_POINT_RULES_H

#include "types.h"

typedef enum {
    POINT_ALLOWED, POINT_INCOMPATIBLE, POINT_ADD_BOTH, POINT_SUBTRACT_RIGHT, POINT_REMAINDER
} UnitPointRule;

static inline UnitPointRule unit_additive_point_rule(Operator op, bool left, bool right, bool same) {
    if (left && right && !same) return POINT_INCOMPATIBLE;
    if (op == ADD && left && right) return POINT_ADD_BOTH;
    if (op == SUB && !left && right) return POINT_SUBTRACT_RIGHT;
    if (op == MOD && (left || right)) return POINT_REMAINDER;
    return POINT_ALLOWED;
}

#endif
