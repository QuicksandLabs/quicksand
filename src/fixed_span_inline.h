#ifndef QS_FIXED_SPAN_INLINE_H
#define QS_FIXED_SPAN_INLINE_H

#include "compiler.h"

// Small exact extents can use bounded inline operations instead of calling
// a dynamic-length kernel. Select the same bound for local and borrowed homes.
static inline uint32_t small_fixed_span_count(Instance *i, int slot) {
    Storage s = i->storage[slot];
    uint32_t count = s.fixed_array ? (uint32_t)(s.fixed_origin->imm >> 32) :
                     s.packed && !s.dynamic_slice ? borrowed_fixed_count(s) : 0;
    return count <= (i->function->optimize_size ? 4u : 8u) ? count : 0;
}

static inline bool inline_fixed_sum_supported(Instance *i, Instruction *op) {
    return op->op == REDUCE && (op->imm >> 8) == SUM && !op->b && !op->c &&
           !op->pins && integer(element(instruction_type(op->imm))) && small_fixed_span_count(i, op->a);
}

static inline bool inline_fixed_search_supported(Instance *i, Instruction *op) {
    int searched = packed_search_list(op);
    Type item = unqualified(element(instruction_type(op->imm))) & ~WRAP;
    return searched && !op->pins && (integer(item) || item == BOOL) && small_fixed_span_count(i, searched);
}

#endif
