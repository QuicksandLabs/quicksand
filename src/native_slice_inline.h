#ifndef QS_NATIVE_SLICE_INLINE_H
#define QS_NATIVE_SLICE_INLINE_H

#include "compiler.h"

/* The ordinary range checker has discharged negative absolute bounds.
 * The remaining contiguous window consists only of unsigned clamping
 * and subtraction over a typed pointer/count span. No helper or
 * ownership action is needed. Relative bounds retain their own path. */
static inline bool inline_absolute_borrowed_slice(Instance *i, Instruction *op) {
    if (!i->storage || op->op != VIEW || op->a <= 0 || op->dst <= 0 ||
        op->a >= i->slots || op->dst >= i->slots || op->contract || op->pins ||
        op->resource || op->reasons || (op->imm & (RELATIVE | REL_END)) ||
        op->slice_plan == SLICE_COPY) return false;
    Type type = instruction_type(op->imm), item = element(type);
    if (!(type & LIST) || list_depth(type) != 1 ||
        !(integer(item) || floating(item) || unqualified(item) == BOOL)) return false;
    Storage source = i->storage[op->a], result = i->storage[op->dst];
    return source.borrowed_list && result.borrowed_list && source.packed && result.packed &&
           source.slice_width == result.slice_width &&
           (source.slice_width == 1 || source.slice_width == 2 ||
            source.slice_width == 4 || source.slice_width == 8);
}

#endif
