#ifndef QS_RANGE_H
#define QS_RANGE_H

#include "compiler.h"

_Static_assert(MAX_SLOTS <= UINT16_MAX, "range slot index");

typedef struct RangeFact {
    int64_t lo, hi;
    uint16_t length, below, origin, ceiling, expression;
    bool nonzero;
    uint32_t slack;
} RangeFact;

static inline RangeFact interval(int64_t low, int64_t high) {
    return (RangeFact){.lo = low, .hi = high, .nonzero = low > 0 || high < 0};
}

static inline RangeFact unconstrained(void) {
    return interval(INT64_MIN, INT64_MAX);
}

static inline bool representable(Type type) {
    return integer(type) && (unqualified(type) & ~WRAP) != U64;
}

static inline RangeFact bounded_fact(RangeFact value, RangeFact limit) {
    if (value.lo < limit.lo) value.lo = limit.lo;
    if (value.hi > limit.hi) value.hi = limit.hi;
    if (value.lo > value.hi) return limit;
    value.nonzero |= value.lo > 0 || value.hi < 0;
    return value;
}

typedef struct {
    RangeFact left, right;
} OperandRanges;

const OperandRanges *operand_ranges(Instance *i, Instruction *op, size_t pc);
RangeFact limits_of(Type type);
RangeFact range_math(Instruction *op, RangeFact a, RangeFact b, unsigned *safe);
RangeFact range_convert(Instruction *op, RangeFact a, unsigned *safe);
void refine(RangeFact *values, Instruction *test, bool taken);
unsigned comparison_paths(RangeFact *values, Instruction *test);
void prove_ranges(Program *p, Instance *i);
void propagate_ranges(Program *p);
void validate_window(Instance *i, size_t start, size_t body, size_t end);

#endif
