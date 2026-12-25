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

/* A private one-span register ABI can return a constant contiguous
 * window directly in its incoming registers. Match the complete leaf
 * body, not a function name or a particular length. No instruction with
 * externally visible work, failure, or control flow is discarded. */
typedef struct {
    uint64_t lo, hi;
    unsigned flags, width;
    bool sliced;
} ConstantSpanLeaf;

static inline bool constant_span_leaf_plan(Instance *i, ConstantSpanLeaf *out) {
    if (!i->typed_register_span_result || i->typed_register_arguments != 2 ||
        i->arguments != 1 || !typed_list_argument(i, 0) || i->slots > 64 ||
        !i->storage || i->directives || i->pin_slots || i->resources || i->needs_cleanup ||
        i->has_handlers || i->diagnostic_stride || i->diagnostic_result_stride || i->native_cleanup_entry)
        return false;
    enum { UNKNOWN_VALUE, CONSTANT_VALUE, INPUT_SPAN, WINDOW_SPAN };
    struct SpanFact { uint64_t bits; unsigned char kind; } facts[64] = {{0}};
    unsigned width = typed_list_width(i, 0);
    if (width != 1 && width != 2 && width != 4 && width != 8) return false;
    facts[1].kind = INPUT_SPAN;
    ConstantSpanLeaf plan = {.width = width};
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->inactive || op->target || op->reasons || op->pins || op->resource ||
            op->a < 0 || op->a >= i->slots || op->dst < 0 || op->dst >= i->slots) return false;
        switch (op->op) {
        case CONSTANT:
            if (!op->dst || op->a || op->b || op->c) return false;
            facts[op->dst] = (struct SpanFact){op->imm, CONSTANT_VALUE};
            break;
        case COPY:
            if (!op->dst || !op->a || op->b || op->c || !facts[op->a].kind) return false;
            if (facts[op->a].kind == CONSTANT_VALUE && (!op->native || owned_type((Type)op->imm))) return false;
            if (facts[op->a].kind != CONSTANT_VALUE &&
                (!i->storage[op->a].borrowed_list || !i->storage[op->dst].borrowed_list ||
                 !i->storage[op->a].packed || !i->storage[op->dst].packed ||
                 i->storage[op->a].slice_width != width || i->storage[op->dst].slice_width != width))
                return false;
            facts[op->dst] = facts[op->a];
            break;
        case DROP:
            if (!op->dst || (!i->storage[op->dst].borrowed_list && facts[op->dst].kind != CONSTANT_VALUE))
                return false;
            facts[op->dst].kind = UNKNOWN_VALUE;
            break;
        case VIEW:
            if (plan.sliced || !inline_absolute_borrowed_slice(i, op) || facts[op->a].kind != INPUT_SPAN ||
                op->b <= 0 || op->b + 1 >= i->slots) return false;
            plan.flags = (unsigned)op->imm & (OMIT_START | OMIT_END);
            if (!(plan.flags & OMIT_START)) {
                if (facts[op->b].kind != CONSTANT_VALUE || facts[op->b].bits > INT64_MAX) return false;
                plan.lo = facts[op->b].bits;
            }
            if (!(plan.flags & OMIT_END)) {
                if (facts[op->b + 1].kind != CONSTANT_VALUE || facts[op->b + 1].bits > INT64_MAX) return false;
                plan.hi = facts[op->b + 1].bits;
            }
            plan.sliced = true;
            facts[op->dst].kind = WINDOW_SPAN;
            break;
        case FINISH:
            if (!op->a || op->next || op->split_result ||
                (facts[op->a].kind != INPUT_SPAN && facts[op->a].kind != WINDOW_SPAN)) return false;
            plan.sliced = facts[op->a].kind == WINDOW_SPAN;
            if (out) *out = plan;
            return true;
        default: return false;
        }
    }
    return false;
}

#endif
