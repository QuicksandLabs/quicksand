#include "unit_point_rules.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);

int main(void) {
    static const Operator operators[] = {ADD, SUB, MOD, EQ, NE, LT, LE, GT, GE};
    unsigned index = nondet_unsigned();
    __ESBMC_assume(index < sizeof(operators) / sizeof(*operators));
    Operator op = operators[index];
    bool left = nondet_bool(), right = nondet_bool(), same = nondet_bool();
    UnitPointRule result = unit_additive_point_rule(op, left, right, same);
    bool compatible = !left || !right || same;
    bool legal = compatible && (op != ADD || !left || !right) &&
                 (op != SUB || left || !right) && (op != MOD || (!left && !right));
    assert((result == POINT_ALLOWED) == legal);
    assert((result == POINT_INCOMPATIBLE) == !compatible);
    if (compatible && op == ADD && left && right) assert(result == POINT_ADD_BOTH);
    if (compatible && op == SUB && !left && right) assert(result == POINT_SUBTRACT_RIGHT);
    if (compatible && op == MOD && (left || right)) assert(result == POINT_REMAINDER);
}
