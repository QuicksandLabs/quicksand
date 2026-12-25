#include "proof.h"
#include "quartz.h"
#include "lean.h"
#include "native_ops.h"
#include "numeric.h"
#include "pipeline.h"
#include "rows.h"
#include "slice_layout.h"
#include <stdlib.h>

typedef struct {
    unsigned from, count;
    bool taken;
} Predecessor;

typedef struct {
    size_t first, end;
    bool ready;
    uint8_t direction;
    RangeFact *entry;
} RangeBlock;

typedef struct {
    bool *protected;
    Token **changed;
    size_t *queue, count;
    unsigned *baseline;
    bool active, freeze;
    size_t begin, limit;
} Audit;

typedef struct {
    unsigned incoming;
    bool safe_increment;
} Iteration;

typedef struct RangeAnalysis {
    size_t count, blocks, width, params, next;
    int slots;
    uint64_t remaining;
    Instruction **code, **expressions;
    int *prior;
    unsigned *safe, *leader, *argument_bounds;
    bool *observed;
    RangeBlock *block;
    Iteration *iterations;
    RangeFact *values, *taken, *input, *outgoing;
    OperandRanges **operands;
    Predecessor *predecessors;
    RangeFact result, output;
    Audit *audit;
    Audit *scratch;
    Obligation *goal;
    ProofFrame proof;
    uint64_t audit_budget;
    unsigned passes;
    bool replay, changed, returned, queued, callee_changed, args_changed, guards, pruned, packs_only, straight;
} Analysis;

const OperandRanges *operand_ranges(Instance *i, Instruction *op, size_t pc) {
    Analysis *a = i->ranges;
    if (!a || !a->operands || pc >= a->count || a->code[pc] != op) return NULL;
    return a->operands[pc];
}

static bool same(RangeFact a, RangeFact b) {
    return a.lo == b.lo && a.hi == b.hi && a.length == b.length &&
           a.below == b.below && a.origin == b.origin && a.ceiling == b.ceiling &&
           a.expression == b.expression && a.nonzero == b.nonzero && a.slack == b.slack;
}

static RangeFact join(RangeFact a, RangeFact b, bool widen) {
    if (a.lo > b.lo) a.lo = widen ? INT64_MIN : b.lo;
    if (a.hi < b.hi) a.hi = widen ? INT64_MAX : b.hi;
    if (a.length != b.length) a.length = 0;
    if (a.below != b.below) a.below = 0;
    if (a.origin != b.origin) a.origin = 0;
    if (a.ceiling != b.ceiling) a.ceiling = 0;
    if (!a.ceiling) a.slack = 0;
    else if (b.slack < a.slack) a.slack = b.slack;
    if (a.expression != b.expression) a.expression = 0;
    a.nonzero &= b.nonzero;
    return a;
}

static RangeFact length_of(RangeFact x) {
    if (x.lo < 0) x.lo = 0;
    if (x.hi > INT32_MAX) x.hi = INT32_MAX;
    return x.lo <= x.hi ? interval(x.lo, x.hi) : interval(0, INT32_MAX);
}

static RangeFact formatted_length(RangeFact value, Type type) {
    if (string(type)) return length_of(value);
    if (!(type & LIST)) return interval(1, formatted_width(type));
    int64_t count = length_of(value).hi;
    if (!count) return interval(2, 2);
    unsigned width = formatted_width(element(type));
    return width ? length_of(interval(2, count * (width + 2))) : interval(2, INT32_MAX);
}

static RangeFact view_length(RangeFact *values, Instruction *op) {
    RangeFact length = length_of(values[op->a]);
    int64_t maximum = length.hi;
    RangeFact start = values[op->b], end = values[op->b + 1];
    if (!(op->imm & (REL_END | OMIT_END)) && end.hi >= 0 && end.hi < maximum) maximum = end.hi;
    if ((op->imm & RELATIVE) && start.lo < 0 && start.lo > -maximum) maximum = -start.lo;
    Type type = instruction_type(op->imm), item = element(type);
    if (type & LIST && list_depth(type) == 1 &&
        (integer(item) || floating(item) || unqualified(item) == BOOL) && !op->contract) {
        SliceExtent extent = contiguous_window_extent((uint32_t)length.lo, (uint32_t)length.hi,
            start.lo, start.hi, end.lo, end.hi, (unsigned)op->imm);
        if (extent.maximum < maximum) maximum = extent.maximum;
        if (extent.minimum <= maximum) return interval(extent.minimum, maximum);
    }
    return interval(0, maximum);
}

static void forget(Analysis *a, RangeFact *fact, int slot, bool grows) {
    if (fact->length == slot) fact->length = 0;
    if (!grows && fact->below == slot) fact->below = 0;
    if (!grows && fact->ceiling == slot) {
        fact->ceiling = 0;
        fact->slack = 0;
    }
    if (fact->origin == slot) fact->origin = 0;
    if (fact->expression) {
        Instruction *expr = a->expressions[fact->expression];
        if (expr->a == slot || expr->b == slot) fact->expression = 0;
    }
}

static bool invalidate(Analysis *a, int slot, RangeFact *value, bool grows) {
    if (a->remaining < (unsigned)a->slots) {
        a->remaining = 0;
        return false;
    }
    a->remaining -= (unsigned)a->slots;
    for (int j = 1; j < a->slots; ++j) forget(a, &a->values[j], slot, grows);
    forget(a, value, slot, grows);
    return true;
}

static inline void replace(Analysis *a, int slot, RangeFact value, bool grows) {
    if (slot && (!a->observed[slot] || invalidate(a, slot, &value, grows))) a->values[slot] = value;
}

static void assign(Analysis *a, int slot, RangeFact value) {
    replace(a, slot, value, false);
}

static bool direct(Instruction *op) {
    if (op->op != INVOKE || op->dispatch) return false;
    Instance *callee = op->callee;
    return !callee->function->receiver && callee->arguments == callee->function->count;
}

static RangeFact passed(RangeFact fact, Type type) {
    if (owned_type(type)) return length_of(fact);
    RangeFact full = limits_of(type);
    if (!representable(type) && unqualified(type) != BOOL) return full;
    if (fact.lo > full.lo) full.lo = fact.lo;
    if (fact.hi < full.hi) full.hi = fact.hi;
    if (full.lo > full.hi) return limits_of(type);
    full.nonzero = fact.nonzero || full.lo > 0 || full.hi < 0;
    return full;
}

static int parameter(Analysis *a, Instruction *op, int slot) {
    if (!slot) return 0;
    for (int j = 0; j < op->callee->arguments; ++j) {
        if (!sequence(op->callee->args[j])) continue;
        int base = op->a + j;
        if (base == slot || a->values[base].origin == slot) return j + 1;
    }
    return 0;
}

static void capture(Analysis *a, Instruction *op) {
    for (int j = 0; j < op->callee->arguments; ++j) {
        RangeFact fact = a->values[op->a + j];
        RangeFact value = passed(fact, op->callee->args[j]);
        value.length = parameter(a, op, fact.length);
        value.below = parameter(a, op, fact.below);
        value.ceiling = parameter(a, op, fact.ceiling);
        if (value.ceiling) value.slack = fact.slack;
        a->outgoing[a->next++] = value;
    }
}

static bool within(RangeFact index, RangeFact length, int base, bool relative) {
    if (relative) return index.hi < 0 && index.lo >= -length.lo;
    return index.lo >= 0 && (index.hi < length.lo || index.below == base);
}

static void offset_bound(RangeFact *sum, RangeFact index, RangeFact off) {
    if (!index.ceiling || off.lo < 0 || off.hi > index.slack) return;
    sum->ceiling = index.ceiling;
    sum->slack = index.slack - (uint32_t)off.hi;
    if (sum->slack) sum->below = index.ceiling;
}

static void operand_bound(RangeFact *index, RangeFact sum, RangeFact off) {
    if (off.lo < 0 || off.lo > INT32_MAX) return;
    uint32_t room = (uint32_t)off.lo;
    if (index->ceiling == sum.ceiling && index->slack >= room) return;
    index->ceiling = sum.ceiling;
    index->slack = room;
    if (room) index->below = sum.ceiling;
    int64_t high = INT32_MAX - (int64_t)room;
    if (index->hi > high && index->lo <= high) index->hi = high;
}

static void bound_expression(Analysis *a, RangeFact *values, int operand) {
    RangeFact sum = values[operand];
    if (!sum.expression || !sum.ceiling) return;
    Instruction *expr = a->expressions[sum.expression];
    if ((expr->imm >> 8) != ADD) return;
    operand_bound(values + expr->a, sum, values[expr->b]);
    operand_bound(values + expr->b, sum, values[expr->a]);
}

static void refine_length(RangeFact *values, RangeFact size) {
    if (!size.length) return;
    RangeFact *collection = values + size.length;
    if (size.lo > collection->hi || size.hi < collection->lo) return;
    if (size.lo > collection->lo) collection->lo = size.lo;
    if (size.hi < collection->hi) collection->hi = size.hi;
}

static void assume(Analysis *a, RangeFact *values, Instruction *test, bool taken) {
    refine(values, test, taken);
    refine_length(values, values[test->a]);
    refine_length(values, values[test->b]);
    if (!a->guards) return;
    bound_expression(a, values, test->a);
    bound_expression(a, values, test->b);
}

static bool unused_probe(Instruction *op, RangeFact *values) {
    switch (op->op) {
    case TABLE_PUT:
        return !length_of(values[op->dst]).hi;
    case TABLE_GET: case TABLE_REMOVE: case TABLE_UPDATE:
        return !length_of(values[op->a]).hi;
    case TABLE_EQUAL: {
        RangeFact left = length_of(values[op->a]), right = length_of(values[op->b]);
        return !left.hi || !right.hi || left.lo > right.hi || right.lo > left.hi;
    }
    case TABLE_COMBINE:
        return (!length_of(values[op->a]).hi && ((Type)op->imm != TABLE_UNION || !length_of(values[op->b]).hi)) ||
               ((Type)op->imm == TABLE_INTERSECTION && !length_of(values[op->b]).hi);
    default: return false;
    }
}

static bool short_text(Instruction *op, RangeFact *values) {
    TextKernel kernel = text_kernel(op);
    if (!kernel) return false;
    RangeFact text = length_of(values[kernel == TEXT_CONTAINS ? op->b : op->a]);
    if (kernel == TEXT_VALIDATE) return text.hi < WIDE_VALIDATE_BYTES;
    if (kernel == TEXT_COUNT && !op->b) return text.hi < WIDE_FIND_BYTES;
    RangeFact pattern = length_of(values[kernel == TEXT_CONTAINS ? op->a : op->b]);
    if (kernel == TEXT_COMPARE || kernel == TEXT_AFFIX)
        return text.hi < WIDE_COMPARE_BYTES || pattern.hi < WIDE_COMPARE_BYTES ||
               (kernel == TEXT_AFFIX && pattern.lo > text.hi);
    return !pattern.hi || text.hi - (pattern.lo ? pattern.lo : 1) + 1 < WIDE_FIND_BYTES;
}

static void vector_facts(Analysis *a, Instruction *op) {
    int count = vector_slots(op, 0);
    if (a->remaining <= (unsigned)count) {
        a->remaining = 0;
        return;
    }
    a->remaining -= (unsigned)count;
    Type type = op->imm & 255;
    Type lane = op->op == VECTOR_COMPARE ? BOOL : vector_scalar(type);
    RangeFact facts[MAX_VECTOR_LANES];
    for (int j = 0; j < count; ++j) {
        if (op->op == VECTOR_REDUCE && lane == BOOL) {
            int high = (op->imm >> 8) == VECTOR_SUM ? vector_lanes(type) : 1;
            facts[j] = interval(0, high);
        } else if (op->op == COPY || op->op == VECTOR_BUILD || op->op == VECTOR_SPLAT) {
            int src = op->a + (op->op == VECTOR_SPLAT ? 0 : j);
            facts[j] = passed(a->values[src], lane);
        } else if (op->op == VECTOR_SELECT) {
            RangeFact left = passed(a->values[op->b + j], lane);
            RangeFact right = passed(a->values[op->c + j], lane);
            facts[j] = join(left, right, false);
        } else facts[j] = limits_of(lane);
    }
    for (int j = 0; j < count; ++j) {
        int slot = op->dst + j;
        if (!a->audit || !a->audit->active || !a->audit->protected[slot]) assign(a, slot, facts[j]);
    }
}

static unsigned transfer(Analysis *a, Instruction *op) {
    if (op->op == PIN || op->op == UNPIN) return 0;
    if (vector_op(op)) {
        vector_facts(a, op);
        return 0;
    }
    RangeFact *values = a->values;
    RangeFact dst = unconstrained();
    unsigned safe = 0;
    if (a->replay && !a->audit && !a->packs_only && (short_text(op, values) || unused_probe(op, values)))
        op->narrow = true;
    switch (op->op) {
    case CONSTANT:
        dst = interval(signed_bits(op->imm), signed_bits(op->imm));
        break;
    case COUNT:
        if (op->native) dst = interval(0, length_of(values[op->a]).hi);
        break;
    case TEXT: case TEXT16: dst = interval((int64_t)op->imm, (int64_t)op->imm); break;
    case VIEW: {
        dst = view_length(values, op);
        Type type = instruction_type(op->imm), item = element(type);
        // A positive absolute slice endpoint clamps to the sequence
        // length. Relative endpoints clamp in either direction. Only
        // a negative non-relative endpoint can produce OutOfBounds.
        if (!op->contract && (type & LIST) && list_depth(type) == 1 &&
            (integer(item) || floating(item) || unqualified(item) == BOOL) &&
            ((op->imm & RELATIVE) || values[op->b].lo >= 0) &&
            ((op->imm & REL_END) || values[op->b + 1].lo >= 0))
            safe |= 1u << P_INDEX;
        break;
    }
    case ARRAY_STORAGE: {
        int64_t length = (int64_t)(op->imm >> 32);
        unsigned mode = array_mode(op->imm);
        if (mode == ARRAY_ELEMENTS) dst = interval(0, 0);
        else if (mode == ARRAY_TEXT) {
            dst = length_of(values[op->a]);
            if (dst.hi > length) dst.hi = length;
            if (dst.lo > length) dst.lo = 0;
        } else dst = interval(length, length);
        break;
    }
    case STACK_ARGS: {
        unsigned count = stack_count(op->imm);
        int64_t minimum = count - (unsigned)__builtin_popcountll(op->spreads);
        int64_t maximum = minimum;
        int offset = op->a;
        for (unsigned j = 0; j < count && op->spreads; ++j) {
            if (op->spreads & (UINT64_C(1) << j)) {
                RangeFact part = length_of(values[offset]);
                minimum += part.lo;
                maximum += part.hi;
            }
            offset += stack_width(op, j);
        }
        dst = length_of(interval(minimum, maximum));
        break;
    }
    case TRANSCODE: {
        RangeFact source = length_of(values[op->a]);
        dst = wide_string(op->imm) ? interval((source.lo + 2) / 3, source.hi) :
              length_of(interval(source.lo, source.hi * 3));
        break;
    }
    case CONCAT: case TEXT_EXTEND: {
        RangeFact x = length_of(values[op->a]), y = length_of(values[op->b]);
        dst = length_of(interval(x.lo + y.lo, x.hi + y.hi));
        break;
    }
    case TEXT_JOIN: case TEXT_FORMAT: {
        dst = op->b ? length_of(values[op->b]) : interval(0, 0);
        for (int j = 0; j < (int)(op->imm & TEXT_PARTS); ++j) {
            Type type = op->op == TEXT_FORMAT ? (unsigned char)op->text[j] : STR;
            RangeFact term = formatted_length(values[op->a + j], type);
            dst = length_of(interval(dst.lo + term.lo, dst.hi + term.hi));
        }
        break;
    }
    case TEXT_REPEAT: {
        RangeFact n = values[op->b], text = length_of(values[op->a]);
        dst = interval(0, INT32_MAX);
        if (n.lo >= 0 && n.hi <= INT32_MAX)
            dst = length_of(interval(text.lo * n.lo, text.hi * n.hi));
        break;
    }
    case STRING_OP: {
        unsigned method = op->imm & 255;
        if (method == VALIDATE || method == TEXT_REVERSED) dst = length_of(values[op->a]);
        else if ((method == UPPER || method == LOWER) && unqualified((Type)(op->imm >> 8)) == UTF8) {
            RangeFact input = length_of(values[op->a]);
            dst = length_of(interval((input.lo + 3) / 4,
                                     input.hi > INT32_MAX / 3 ? INT32_MAX : input.hi * 3));
        }
        else if ((method == UPPER || method == LOWER) && !wide_string((Type)(op->imm >> 8)))
            dst = length_of(values[op->a]);
        if (method == STRIP || method == LSTRIP || method == RSTRIP)
            dst = interval(0, length_of(values[op->a]).hi);
        if (method == STARTS || method == ENDS) dst = interval(0, 1);
        break;
    }
    case COPY: case CLONE: case ROW_CLONE:
        dst = values[op->a];
        if ((op->op == ROW_CLONE || sequence(op->imm)) && a->observed[op->a]) dst.origin = op->a;
        break;
    case MATH: {
        int prev = a->prior ? a->prior[op->dst] : 0;
        if (prev && values[prev].expression == prev) {
            dst = values[prev];
            safe |= 1u << P_OVERFLOW;
        } else dst = range_math(op, values[op->a], values[op->b], &safe);
        if ((op->imm >> 8) == ADD && !(op->imm & WRAP) && representable(op->imm & 255)) {
            offset_bound(&dst, values[op->a], values[op->b]);
            offset_bound(&dst, values[op->b], values[op->a]);
        }
        if (a->expressions && a->expressions[op->dst] == op) dst.expression = (uint16_t)op->dst;
        break;
    }
    case CONVERT: dst = range_convert(op, values[op->a], &safe); break;
    case COMPARE: {
        unsigned paths = comparison_paths(values, op);
        dst = interval(paths == ONLY_JUMP, paths != ONLY_NEXT);
        break;
    }
    case TABLE_CLEAR: dst = interval(0, 0); break;
    case TABLE_NEW: dst = interval(1, 1); break;
    case TABLE_PUT: case TABLE_UPDATE: {
        RangeFact old = length_of(values[op->dst]);
        int64_t add = op->op == TABLE_PUT ? 1 : length_of(values[op->a]).hi;
        dst = length_of(interval(old.lo, old.hi + add));
        break;
    }
    case TABLE_COMBINE: {
        RangeFact left = length_of(values[op->a]), right = length_of(values[op->b]);
        int64_t hi = left.hi;
        if ((Type)op->imm == TABLE_UNION) hi += right.hi;
        if ((Type)op->imm == TABLE_INTERSECTION && right.hi < hi) hi = right.hi;
        dst = length_of(interval(0, hi));
        break;
    }
    case TABLE_STEP:
        assign(a, op->b, interval(0, INT32_MAX));
        dst = interval(0, 1);
        break;
    case TABLE_GET: case TABLE_READ: dst = limits_of(op->imm >> 32); break;
    case TABLE_REMOVE:
        assign(a, op->a, interval(0, length_of(values[op->a]).hi));
        dst = limits_of(op->imm >> 32);
        break;
    case TABLE_REPLACE: return 0;
    case TABLE_EQUAL: dst = interval(0, 1); break;
    case TABLE_COLLECT: dst = length_of(values[op->a]); break;
    case ROW_ORDER: dst = interval(0, length_of(values[op->a]).hi); break;
    case NEW_LIST: case ROW_NEW: case ROW_CLEAR:
        if (path_indices(op)) return 0;
        dst = interval(0, 0);
        break;
    case REVERSE: case SORT: case ROW_REVERSE: case ROW_SORT: case DROP: return 0;
    case LENGTH:
        dst = length_of(values[op->a]);
        dst.length = op->a;
        break;
    case APPEND: case INSERT: case EXTEND: case ROW_APPEND: case ROW_INSERT: case ROW_EXTEND: {
        if (path_indices(op)) return 0;
        RangeFact base = length_of(values[op->dst]);
        RangeFact amount = op->op == EXTEND || op->op == ROW_EXTEND ? length_of(values[op->a]) : interval(1, 1);
        replace(a, op->dst, length_of(interval(base.lo + amount.lo, base.hi + amount.hi)), true);
        return 0;
    }
    case ROW_GET: case ROW_SET: case ROW_REMOVE: {
        int base = op->op == ROW_SET ? op->dst : op->a;
        RangeFact length = length_of(values[base]);
        if ((op->imm & ROW_LAST) ? length.lo > 0 : within(values[op->b], length, base, op->imm & RELATIVE))
            safe |= 1u << P_INDEX;
        if (op->op == ROW_SET) return safe & op->reasons;
        if (op->op == ROW_REMOVE && (!a->audit || !a->audit->active || !a->audit->protected[base]))
            assign(a, base, length_of(interval(length.lo - 1, length.hi - 1)));
        Type type = row_operand(op);
        Record *record_type = record(type);
        const uint32_t *sizes = row_inline_sizes(op);
        int count = value_slots(type);
        if (a->remaining <= (unsigned)count) {
            a->remaining = 0;
            return 0;
        }
        a->remaining -= (unsigned)count;
        for (int j = 0; j < count; ++j) {
            int slot = op->dst + j;
            if (a->audit && a->audit->active && a->audit->protected[slot]) continue;
            Type item = record_type ? record_type->flat[j] : type;
            if (sizes && sizes[j]) assign(a, slot, interval(string(item) ? 0 : sizes[j], sizes[j]));
            else assign(a, slot, limits_of(item));
        }
        return safe & op->reasons;
    }
    case POP: case REMOVE: {
        if (path_indices(op)) break;
        RangeFact length = length_of(values[op->a]);
        if (!a->audit || !a->audit->active || !a->audit->protected[op->a])
            assign(a, op->a, length_of(interval(length.lo - 1, length.hi - 1)));
        break;
    }
    case REDUCE: {
        Type type = element(instruction_type(op->imm));
        if (!a->audit && !a->packs_only && a->replay && integer(type) &&
            (instruction_type(op->imm) & LIST) && (op->imm >> 8) == SUM && !op->b && !op->c) {
            RangeFact count = length_of(values[op->a]);
            if (count.lo == count.hi && count.hi <= 8)
                op->proven_sum_count = (uint8_t)(count.hi + 1);
        }
        if (!a->audit && !a->packs_only && a->replay && (type & WRAP) && (op->imm >> 8) == SUM &&
            length_of(values[op->a]).hi < WIDE_SUM_BYTES / element_bytes(type))
            op->narrow = true;
        dst = limits_of(type);
        break;
    }
    case PAR_UNIQUE: case PAR_STORE: return 0;
    case PAR_FOR:
        if (op->imm & LIST) return 0;
        dst = limits_of(instruction_type(op->imm));
        break;
    case GET: case CHECK_INDEX: case SET: case PREFETCH: {
        int base = op->op == SET ? op->dst : op->a;
        RangeFact length = length_of(values[base]);
        if (op->b && op->native && within(values[op->b], length, base, op->imm & RELATIVE))
            safe |= 1u << P_INDEX;
        if (op->op == CHECK_INDEX && (op->reasons & (1u << P_INDEX)) &&
            !(op->imm & RELATIVE) && values[op->b].hi >= 0) {
            RangeFact *index = values + op->b;
            if (index->lo < 0) index->lo = 0;
            index->below = (uint16_t)base;
        }
        if (op->op != GET) return safe & op->reasons;
        dst = limits_of(element(instruction_type(op->imm)));
        break;
    }
    case CATCH:
        if (typed_outcome_payload(op) && op->dst)
            for (int j = 1; j < value_slots(typed_outcome_payload(op)); ++j)
                assign(a, op->dst + j, unconstrained());
        break;
    case TASK_AWAIT: case THREAD_JOIN: case INVOKE:
        if (a->replay && !a->packs_only && direct(op)) capture(a, op);
        for (int j = 1; j < op->callee->results; ++j) assign(a, op->dst + j, unconstrained());
        dst = limits_of(op->callee->result);
        if (a->passes && direct(op) && op->callee->ranges) dst = op->callee->ranges->result;
        break;
    case FINISH:
        if (a->replay && op->a) {
            RangeFact result = passed(values[op->a], op->imm);
            a->output = a->returned ? join(a->output, result, false) : result;
            a->returned = true;
        }
        return 0;
    default: break;
    }
    if (!a->audit || !a->audit->active || !a->audit->protected[op->dst]) assign(a, op->dst, dst);
    return safe & op->reasons;
}

static Instruction *comparison(Analysis *a, RangeBlock *b, Instruction *last) {
    if (last->op == IF_COMPARE) return last;
    if (last->op != IF_TRUE && last->op != IF_FALSE) return NULL;
    int slot = last->a;
    for (size_t pc = b->end - 1; pc > b->first;) {
        Instruction *op = a->code[--pc];
        if (op->op == LABEL) continue;
        if (op->dst != slot) return NULL;
        if (op->op == COMPARE) return op;
        if (op->op != COPY || unqualified(op->imm) != BOOL) return NULL;
        slot = op->a;
    }
    return NULL;
}

static bool propagate(Analysis *a, size_t source, size_t target, RangeFact *values) {
    if (target >= a->blocks || a->remaining <= (unsigned)a->slots) return false;
    a->remaining -= (unsigned)a->slots;
    RangeBlock *b = a->block + target;
    if (!b->ready) {
        if (a->replay) return false;
        memcpy(b->entry, values, a->width);
        b->ready = a->changed = true;
        return true;
    }
    for (int j = 1; j < a->slots; ++j) {
        RangeFact before = b->entry[j];
        RangeFact both = join(before, values[j], target <= source);
        if (same(before, both)) continue;
        if (a->replay) return false;
        b->entry[j] = both;
        a->changed = true;
    }
    return true;
}

static bool cursor_test(Instruction *op, Operator kind, int cursor, int end) {
    return op->op == IF_COMPARE && op->imm == (I64 | ((uint64_t)kind << 8)) &&
           op->a == cursor && op->b == end && op->target;
}

static void count_iterations(Analysis *a, size_t start) {
    Instruction **code = a->code;
    if (a->count - start < 10 || code[start + 1]->op != ITER_END) return;
    Instruction *begin = code[start], *limit = code[start + 1], *enter = code[start + 2];
    if (begin->a != limit->a || !cursor_test(enter, EQ, begin->dst, limit->dst)) return;
    size_t first = start + 3, exit = enter->target->position - 1;
    if (exit < first + 6 || exit >= a->count || code[first]->op != LABEL ||
        a->remaining <= 2 * (exit - first)) return;
    Instruction *advance = code[exit - 2], *again = code[exit - 1];
    if (advance->op != ITER_NEXT || advance->a != begin->a || advance->b != begin->dst ||
        advance->dst != begin->dst || advance->imm != limit->imm ||
        !cursor_test(again, NE, begin->dst, limit->dst) || again->target != code[first]->target) return;
    a->remaining -= 2 * (exit - first);
    size_t update = 0;
    unsigned incoming = 0, internal = 1;
    for (size_t pc = first; pc < exit; ++pc) {
        Instruction *op = code[pc];
        incoming += a->iterations[pc].incoming;
        if (pc >= exit - 2) continue;
        if (op->dst && (op->dst == begin->a || op->dst == begin->dst || op->dst == limit->dst)) return;
        if (op->op == LABEL) {
            if (op->target->detached || op->target->resume) return;
            continue;
        }
        if (op->target) {
            if (op->op != JUMP && op->op != IF_COMPARE && op->op != IF_FALSE && op->op != IF_TRUE) return;
            size_t target = op->target->position - 1;
            if (target <= pc || target > exit || code[target]->op != LABEL) return;
            if (target < exit) ++internal;
            continue;
        }
        switch (op->op) {
        case ITER_LOAD: case CONSTANT: case COMPARE: case CONVERT: case COPY: break;
        case MATH:
            if ((op->reasons & (1u << P_OVERFLOW)) && (op->imm >> 8 == ADD || op->imm >> 8 == SUB) &&
                code[pc - 1]->op == CONSTANT && code[pc - 1]->dst == op->b &&
                code[pc + 1]->op == COPY && code[pc + 1]->a == op->dst && code[pc + 1]->dst == op->a) {
                if (update) return;
                update = pc;
            }
            break;
        default: return;
        }
    }
    if (!update || incoming != internal) return;
    Instruction *op = code[update];
    Type type = op->imm & 255;
    if (!representable(type) || (type & WRAP) || code[update + 1]->imm != type || op->a >= begin->dst) return;
    for (size_t pc = first; pc < exit - 2; ++pc)
        if (pc != update + 1 && code[pc]->dst == op->a) return;
    RangeFact initial = a->values[op->a], bounds = limits_of(type);
    if (initial.lo < bounds.lo || initial.hi > bounds.hi || initial.lo > initial.hi) return;
    __int128_t delta = signed_bits(code[update - 1]->imm);
    if (op->imm >> 8 == SUB) delta = -delta;
    delta *= length_of(a->values[begin->a]).hi;
    if (initial.lo + delta >= bounds.lo && initial.hi + delta <= bounds.hi)
        a->iterations[update].safe_increment = true;
}

static void ancestors(Analysis *a) {
    memset(a->predecessors, 0, a->blocks * sizeof(*a->predecessors));
    for (size_t j = 0; j < a->blocks; ++j) {
        if (!a->block[j].ready) continue;
        Instruction *last = a->code[a->block[j].end - 1];
        if (last->target && last->op != LABEL) {
            Predecessor *edge = a->predecessors + a->leader[last->target->position - 1];
            ++edge->count;
            edge->from = (unsigned)j;
            edge->taken = true;
        }
        if (j + 1 == a->blocks || last->op == JUMP || last->op == FINISH ||
            last->op == PROPAGATE || last->op == FAIL) continue;
        Predecessor *edge = a->predecessors + j + 1;
        ++edge->count;
        edge->from = (unsigned)j;
        edge->taken = false;
    }
}

static void path_conditions(Analysis *a, QuartzClause *q, size_t n, size_t pc) {
    Instance *i = a->proof.instance;
    q->guards = 0;
    if (i->arguments != i->function->count || i->function->receiver || !a->predecessors) return;
    for (unsigned depth = 0; n && depth < 64 && q->guards < QUARTZ_GUARDS; ++depth) {
        Predecessor edge = a->predecessors[n];
        if (!depth && pc == a->block[n].first && a->code[pc]->op == LABEL)
            edge = (Predecessor){.count = 1, .from = (unsigned)n - 1};
        if (edge.count != 1 || edge.from >= n) break;
        n = edge.from;
        RangeBlock *b = a->block + n;
        Instruction *last = a->code[b->end - 1];
        Instruction *test = comparison(a, b, last);
        if (!test || (test->imm >> 8) < EQ || (test->imm >> 8) > GE) continue;
        Type t = test->imm & 255;
        int x = test->a, y = test->b;
        if (!representable(t) || x <= 0 || y <= 0 || x > i->arguments || y > i->arguments ||
            a->proof.changed[x] || a->proof.changed[y] ||
            unqualified(i->args[x - 1]) != t || unqualified(i->args[y - 1]) != t) continue;
        q->guard[q->guards++] = (QuartzGuard){test, edge.taken != (last->op == IF_FALSE)};
    }
}

static bool step(Analysis *a, size_t n) {
    RangeBlock *b = a->block + n;
    if (!b->ready) return true;
    if (a->remaining <= b->end - b->first) return false;
    a->remaining -= b->end - b->first;
    memcpy(a->values, b->entry, a->width);
    for (size_t pc = b->first; pc < b->end; ++pc) {
        if (a->audit) a->audit->active = a->audit->freeze && pc >= a->audit->begin && pc < a->audit->limit;
        while (a->goal && a->goal->pc <= pc) {
            Obligation *goal = a->goal;
            a->goal = goal->next;
            if (goal->constant || goal->pc < pc) continue;
            ProofFrame frame = a->proof;
            frame.values = a->values;
            frame.inputs = a->input;
            goal->pending = assess(goal, frame);
            if (goal->quartz) path_conditions(a, goal->quartz, n, pc);
        }
        if (a->replay && a->operands && !a->audit) {
            Instruction *op = a->code[pc];
            if ((op->op == MATH || op->op == CONVERT) && (op->reasons || op->discharged)) {
                if (!a->operands[pc]) a->operands[pc] = allocate(sizeof(OperandRanges));
                *a->operands[pc] = (OperandRanges){a->values[op->a], a->values[op->b]};
            }
        }
        unsigned safe = transfer(a, a->code[pc]);
        if (!a->remaining) return false;
        if (a->replay) {
            if (a->iterations && !a->audit && !a->packs_only) {
                if (a->code[pc]->op == ITER_BEGIN) count_iterations(a, pc);
                if (a->iterations[pc].safe_increment) safe |= a->code[pc]->reasons & (1u << P_OVERFLOW);
            }
            a->safe[pc] = safe;
        }
        if (a->replay && !a->audit && a->argument_bounds) {
            Instruction *op = a->code[pc];
            if ((op->op == STACK_ARGS && op->spreads) || pending_format(op))
                a->argument_bounds[pc] = (unsigned)length_of(a->values[op->dst]).hi;
        }
    }
    Instruction *last = a->code[b->end - 1];
    Opcode code = last->op;
    if (last->target && code != LABEL) {
        size_t target = a->leader[last->target->position - 1];
        if (code == JUMP) return propagate(a, n, target, a->values);
        if (a->replay && !a->audit) {
            if (code == IF_COMPARE) b->direction = comparison_paths(a->values, last);
            if (index_table(last)) {
                RangeFact index = a->values[last->a];
                if (index.lo >= 0 && index.hi < (int64_t)(last->imm >> 32))
                    a->safe[b->end - 1] |= 1u << P_INDEX;
            }
            if (code == IF_TRUE || code == IF_FALSE) {
                RangeFact value = a->values[last->a];
                b->direction = BOTH_PATHS;
                if (value.lo == value.hi && (value.lo == 0 || value.lo == 1))
                    b->direction = (code == IF_TRUE) == (value.lo == 1) ? ONLY_JUMP : ONLY_NEXT;
            }
        }
        Instruction *test = comparison(a, b, last);
        if (test) {
            if (a->replay && code == IF_COMPARE && last->next && last->next->op == FAIL &&
                last->next->imm == P_PRECHECK && last->next->next && last->next->next->op == LABEL &&
                last->target == last->next->next->target && comparison_paths(a->values, test) == ONLY_JUMP)
                a->safe[b->end - 1] |= 1u << P_PRECHECK;
            memcpy(a->taken, a->values, a->width);
            assume(a, a->taken, test, code != IF_FALSE);
            assume(a, a->values, test, code == IF_FALSE);
        } else if (code == IF_TAG || code == IF_REASON || code == IF_TRUE || code == IF_FALSE ||
                   code == TABLE_GET || code == TABLE_REMOVE) {
            memcpy(a->taken, a->values, a->width);
            if (code == TABLE_GET || code == TABLE_REMOVE) a->taken[last->dst] = unconstrained();
        } else {
            for (int j = 0; j < a->slots; ++j) a->taken[j] = unconstrained();
        }
        if (!propagate(a, n, target, a->taken)) return false;
    }
    if (code == FINISH || code == PROPAGATE || code == FAIL) return true;
    return n + 1 == a->blocks || propagate(a, n, n + 1, a->values);
}

static bool solve(Analysis *a, Instance *i) {
    a->replay = a->returned = false;
    a->goal = NULL;
    a->next = 0;
    for (size_t n = 0; n < a->blocks; ++n) a->block[n].ready = false;
    RangeBlock *first = a->block;
    first->ready = true;
    for (int j = 0; j < i->slots; ++j) first->entry[j] = unconstrained();
    int next = 1;
    for (int j = 0; j < i->function->count; ++j) {
        first->entry[next] = a->input ? a->input[j] : limits_of(i->args[j]);
        uint32_t shape = parameter_shape(i, j);
        if (shape) {
            if (!string(i->args[j])) first->entry[next] = interval(shape, shape);
            else if (first->entry[next].hi > shape) first->entry[next].hi = shape;
        }
        next += value_slots(i->args[j]);
    }
    if (a->straight && a->blocks == 1 && !a->audit) {
        if (a->remaining <= a->count) return false;
        a->remaining -= a->count;
    } else {
        do {
            a->changed = false;
            for (size_t n = 0; n < a->blocks; ++n)
                if (!step(a, n)) return false;
        } while (a->changed);
    }
    a->replay = true;
    if (a->iterations && !a->audit)
        for (size_t pc = 0; pc < a->count; ++pc) a->iterations[pc].safe_increment = false;
    if (!a->audit && !a->packs_only) {
        if (a->predecessors) ancestors(a);
        a->goal = i->proofs;
        for (Obligation *g = a->goal; g; g = g->next) {
            g->pending = OPEN_GOAL;
            if (g->quartz) g->quartz->observed = g->quartz->published = false;
        }
    }
    for (size_t n = 0; n < a->blocks; ++n)
        if (!step(a, n)) return false;
    return true;
}

static void publish_packs(Analysis *a) {
    if (!a->argument_bounds) return;
    for (size_t n = 0; n < a->blocks; ++n) {
        RangeBlock *b = a->block + n;
        if (!b->ready) continue;
        for (size_t pc = b->first; pc < b->end; ++pc) {
            Instruction *op = a->code[pc];
            if (op->op == STACK_ARGS && op->spreads)
                op->imm = ((uint64_t)a->argument_bounds[pc] << 32) | (uint32_t)op->imm;
            else if (pending_format(op))
                op->scratch = (a->argument_bounds[pc] + TEXT_PREFIX + 1 + 15) / 16;
        }
    }
}

static void publish(Analysis *a, Instance *i) {
    for (Obligation *g = i->proofs; g; g = g->next) {
        if (!g->constant) g->state = g->pending;
        if (g->quartz) g->quartz->published = g->quartz->observed;
    }
    a->result = a->returned ? passed(a->output, i->result) : limits_of(i->result);
    a->args_changed = false;
    size_t offset = 0;
    for (size_t n = 0; n < a->blocks; ++n) {
        RangeBlock *b = a->block + n;
        if (!b->ready) continue;
        Instruction *last = a->code[b->end - 1];
        if (b->direction && !last->direction) {
            last->direction = b->direction;
            a->pruned = true;
        }
        for (size_t pc = b->first; pc < b->end; ++pc) {
            Instruction *op = a->code[pc];
            if (!direct(op) || !op->callee->arguments) continue;
            size_t bytes = (size_t)op->callee->arguments * sizeof(RangeFact);
            if (!op->call_ranges) op->call_ranges = allocate(bytes);
            else for (int j = 0; j < op->callee->arguments; ++j) {
                if (!same(op->call_ranges[j], a->outgoing[offset + j])) a->args_changed = true;
            }
            memcpy(op->call_ranges, a->outgoing + offset, bytes);
            offset += (size_t)op->callee->arguments;
        }
    }
    if (offset != a->next) fatal("inconsistent call range information");
}

static void discharge(Analysis *a, Instance *i) {
    unsigned original = 0, kept = 0;
    for (size_t pc = 0; pc < a->count; ++pc) {
        Instruction *op = a->code[pc];
        if (op->op == IF_COMPARE && (a->safe[pc] & (1u << P_PRECHECK)))
            a->safe[pc + 1] |= 1u << P_PRECHECK;
        if (index_table(op) && (a->safe[pc] & (1u << P_INDEX))) {
            size_t failure = pc + (op->imm >> 32);
            while (failure < a->count && a->code[failure]->op == DROP) ++failure;
            if (failure >= a->count || a->code[failure]->op != FAIL || a->code[failure]->imm != P_INDEX)
                fatal("missing checked index dispatch failure");
            a->safe[failure] |= 1u << P_INDEX;
            a->safe[pc] &= ~(1u << P_INDEX);
        }
        original |= op->reasons & ~op->handled;
        op->discharged |= a->safe[pc];
        op->reasons &= ~a->safe[pc];
        kept |= op->reasons & ~op->handled;
    }
    i->reason_mask &= ~(original & ~kept);
}

static bool analyze_ranges(Analysis *a, Instance *i) {
    if (!a->audit && !a->packs_only)
        for (size_t pc = 0; pc < a->count; ++pc) a->code[pc]->proven_sum_count = 0;
    size_t count = (a->blocks + 2) * a->slots + a->params;
    RangeFact local[96];
    RangeFact *storage = count <= 96 ? local : calloc(count, sizeof(*storage));
    if (!storage) return false;
    a->values = storage;
    a->taken = storage + a->slots;
    a->outgoing = storage + (a->blocks + 2) * a->slots;
    for (size_t n = 0; n < a->blocks; ++n) a->block[n].entry = storage + (n + 2) * a->slots;
    bool complete = solve(a, i);
    if (!complete && !a->audit && !a->packs_only)
        for (size_t pc = 0; pc < a->count; ++pc) a->code[pc]->proven_sum_count = 0;
    if (complete && !a->audit) {
        publish_packs(a);
        if (!a->packs_only) {
            publish(a, i);
            discharge(a, i);
        }
    }
    if (storage != local) free(storage);
    a->values = a->taken = a->outgoing = NULL;
    ++a->passes;
    return complete;
}

static void guard_expressions(Analysis *a) {
    size_t slots = (size_t)a->slots;
    a->expressions = allocate(slots * sizeof(*a->expressions));
    a->prior = allocate(slots * sizeof(*a->prior));
    int *by_lhs = allocate(slots * sizeof(*by_lhs));
    bool guard = false;
    for (size_t pc = 0; pc < a->count; ++pc) {
        Instruction *op = a->code[pc];
        if (op->op == CHECK_SCOPE) guard = op->imm == CHECK_START;
        if (op->op != MATH || (op->imm >> 8) > MUL ||
            (op->imm & WRAP) || !representable(op->imm & 255)) continue;
        int source = by_lhs[op->a];
        if (source) {
            Instruction *expr = a->expressions[source];
            if (expr->b == op->b && expr->imm == op->imm) a->prior[op->dst] = source;
        }
        if (!guard) continue;
        a->expressions[op->dst] = op;
        by_lhs[op->a] = op->dst;
        a->observed[op->a] = a->observed[op->b] = true;
    }
}

static bool scalar_step(Instruction *op) {
    if (op->target) return false;
    switch (op->op) {
    case CONSTANT: case COPY: case DROP: case CONVERT: case MATH: case COMPARE: case INVOKE: case FINISH:
    case READ_BINDING: case WRITE_BINDING: case MUTATE_BINDING: case MOVE_BINDING: case END_BINDING:
        return !vector_op(op);
    default:
        return false;
    }
}

void prove_ranges(Program *p, Instance *i) {
    if (!i->first || (i->needs_cleanup && !i->stack_args)) return;
    Analysis a = {.slots = i->slots, .width = (size_t)i->slots * sizeof(RangeFact)};
    if (i->needs_cleanup) {
        for (Resource *r = i->resources; r; r = r->next)
            if (!r->record->worker && !r->record->task) return;
        a.packs_only = true;
    }
    a.remaining = (uint64_t)p->proof_budget * 16;
    a.straight = true;
    bool iteration = false;
    bool candidate = i->result != VOID && i->result != NEVER && !i->function->test && p->main != i &&
                     (representable(i->result) || unqualified(i->result) == BOOL || sequence(i->result));
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op >= SCHED_OPEN && op->op <= POINTER_EQUAL) return;
        if (a.straight && !scalar_step(op)) a.straight = false;
        bool handle = a.packs_only && (op->op == ACQUIRE || op->op == CONSUME);
        if ((op->op >= BORROW_VIEW && !handle && !row_operation(op)) ||
            (op->op >= ENTER_SCOPE && op->op < ITER_BEGIN)) return;
        if (op->op == ITER_BEGIN) iteration = true;
        if (op->op == CHECK_SCOPE) candidate = a.guards = true;
        if (op->op == STACK_ARGS || pending_format(op)) candidate = true;
        if (op->op == IF_COMPARE || op->op == IF_TRUE || op->op == IF_FALSE) candidate = true;
        if (!a.packs_only && direct(op) && op->callee->arguments) {
            candidate = true;
            a.params += (size_t)op->callee->arguments;
        }
        if (((op->native || row_operation(op)) && (op->reasons & PANIC_MASK)) ||
            (op->op == REDUCE && ((op->imm & WRAP) || (op->imm >> 8) == SUM)) ||
            text_kernel(op) || probes_table(op->op))
            candidate = true;
        if (++a.count > MAX_TOKENS) return;
    }
    if (i->proofs) {
        int count = 0;
        for (Obligation *g = i->proofs; g; g = g->next) {
            if (g->constant) continue;
            candidate = true;
            if (g->limit - g->base > count) count = g->limit - g->base;
        }
        a.proof.instance = i;
        a.proof.locals = allocate((size_t)count * sizeof(ProofValue));
        a.proof.changed = allocate((size_t)i->slots * sizeof(bool));
    }
    if (!candidate || (a.count > a.remaining && !a.guards)) return;
    a.code = allocate(a.count * sizeof(*a.code));
    a.leader = allocate(a.count * sizeof(*a.leader));
    a.safe = allocate(a.count * sizeof(*a.safe));
    if (p->lean_model) a.operands = allocate(a.count * sizeof(*a.operands));
    if (iteration) a.iterations = allocate(a.count * sizeof(*a.iterations));
    if (i->stack_args || i->format_bounds) a.argument_bounds = allocate(a.count * sizeof(*a.argument_bounds));
    a.observed = allocate((size_t)i->slots * sizeof(*a.observed));
    size_t pc = 0;
    a.leader[0] = 1;
    for (Instruction *op = i->first; op; op = op->next, ++pc) {
        a.code[pc] = op;
        if (i->proofs && op->op != DROP) {
            if (op->dst) {
                int outputs = vector_op(op) ? vector_slots(op, 0) : row_operation(op) ? row_slots(op, 0) :
                              op->op == INVOKE ? op->callee->results : 1;
                for (int j = 0; j < outputs; ++j) a.proof.changed[op->dst + j] = true;
            }
            if (op->op == POP || op->op == REMOVE || op->op == TABLE_REMOVE || op->op == ROW_REMOVE)
                a.proof.changed[op->a] = true;
        }
        if (op->op == LENGTH || op->op == CHECK_INDEX) a.observed[op->a] = true;
        bool target = op->target && op->op != LABEL;
        if (target) {
            size_t position = op->target->position;
            if (!position || position > a.count) return;
            a.leader[position - 1] = 1;
            if (iteration) ++a.iterations[position - 1].incoming;
        }
        if (pc + 1 < a.count && (target || op->op == FINISH || op->op == FAIL || op->op == PROPAGATE))
            a.leader[pc + 1] = 1;
    }
    if (a.guards) guard_expressions(&a);
    for (pc = 0; pc < a.count; ++pc) a.blocks += a.leader[pc];
    if (a.width * (a.blocks + 2) + a.params * sizeof(RangeFact) > (8u << 20)) return;
    a.block = allocate(a.blocks * sizeof(*a.block));
    size_t block = 0;
    for (pc = 0; pc < a.count; ++pc) {
        if (!a.leader[pc]) continue;
        if (block) a.block[block - 1].end = pc;
        a.leader[pc] = (unsigned)block;
        a.block[block].first = pc;
        ++block;
    }
    a.block[block - 1].end = a.count;
    for (Obligation *g = i->proofs; g; g = g->next) {
        if (!g->quartz) continue;
        a.predecessors = allocate(a.blocks * sizeof(*a.predecessors));
        break;
    }
    bool complete = a.remaining && analyze_ranges(&a, i);
    if (a.packs_only) return;
    if (a.guards || complete) {
        if (!complete) {
            a.remaining = 0;
            a.result = limits_of(i->result);
        }
        a.audit_budget = 16000000;
        i->ranges = allocate(sizeof(a));
        *i->ranges = a;
    }
}

static void reached(Audit *audit, size_t pc, Token *changed) {
    if (pc < audit->begin || pc >= audit->limit || audit->changed[pc]) return;
    audit->changed[pc] = changed;
    audit->queue[audit->count++] = pc;
}

static bool changes(Analysis *a, Audit *audit) {
    bool checks = false;
    for (size_t pc = audit->begin; pc < audit->limit; ++pc) {
        Instruction *op = a->code[pc];
        if (op->reasons & PANIC_MASK) checks = true;
        int slot = 0;
        switch (op->op) {
        case REMOVE: case POP: case TABLE_REMOVE: case ROW_REMOVE: slot = op->a; break;
        case ROW_NEW: case ROW_CLEAR: slot = op->dst; break;
        case TABLE_CLEAR: case TABLE_PUT: case TABLE_UPDATE: slot = op->dst; break;
        case COPY: case NEW_LIST: case TEXT_REPEAT: case TEXT_EXTEND: case TEXT_JOIN: slot = op->dst; break;
        default: break;
        }
        if (slot) {
            int count = vector_op(op) ? vector_slots(op, 0) : 1;
            for (int j = 0; j < count; ++j)
                if (audit->protected[slot + j]) reached(audit, pc + 1, op->token);
        }
    }
    if (!checks || !audit->count) return false;
    while (audit->count) {
        size_t pc = audit->queue[--audit->count];
        Instruction *op = a->code[pc];
        if (op->op != LABEL && op->target) reached(audit, op->target->position - 1, audit->changed[pc]);
        if (op->op != JUMP && op->op != FAIL && op->op != PROPAGATE && op->op != FINISH)
            reached(audit, pc + 1, audit->changed[pc]);
    }
    return true;
}

static void protect_inputs(Analysis *a, Audit *audit, size_t start, size_t body, bool enabled) {
    for (size_t pc = start; pc < body; ++pc) {
        Instruction *op = a->code[pc];
        if (op->op == CHECK_SCOPE && (op->imm & 255) == CHECK_HOLD) {
            size_t slot = op->imm >> 8;
            if (slot >= (size_t)a->slots) fatal("invalid precheck binding");
            audit->protected[slot] = enabled;
        } else if (vector_op(op)) {
            int slots[] = {0, op->a, op->b, op->c};
            for (unsigned k = 1; k < 4; ++k) {
                if (!slots[k]) continue;
                int count = vector_slots(op, k);
                for (int j = 0; j < count; ++j) audit->protected[slots[k] + j] = enabled;
            }
        } else if (op->op == COMPARE || op->op == IF_COMPARE || op->op == MATH ||
                   op->op == COPY || op->op == CONVERT || op->op == LENGTH) {
            if (op->a) audit->protected[op->a] = enabled;
            if (op->b) audit->protected[op->b] = enabled;
        }
    }
}

void validate_window(Instance *i, size_t start, size_t body, size_t end) {
    Analysis *a = i->ranges;
    if (!a) return;
    if (start >= body || body >= end || end >= a->count) fatal("invalid precheck window");
    if (!a->scratch) {
        Audit *scratch = a->scratch = allocate(sizeof(Audit));
        scratch->protected = allocate((size_t)a->slots * sizeof(bool));
        scratch->changed = allocate(a->count * sizeof(Token *));
        scratch->queue = allocate(a->count * sizeof(size_t));
        scratch->baseline = allocate(a->count * sizeof(unsigned));
    }
    Audit *audit = a->scratch;
    audit->begin = body + 1;
    audit->limit = end;
    audit->count = 0;
    memset(audit->changed + body, 0, (end - body) * sizeof(Token *));
    protect_inputs(a, audit, start, body, true);
    if (changes(a, audit)) {
        Analysis diagnostic = *a;
        diagnostic.audit = audit;
        diagnostic.remaining = a->audit_budget;
        audit->freeze = false;
        diagnostic.safe = audit->baseline;
        memset(diagnostic.safe, 0, a->count * sizeof(unsigned));
        if (!analyze_ranges(&diagnostic, i))
            error(a->code[start]->token, "precheck analysis limit reached, split the block");
        audit->freeze = true;
        diagnostic.passes = a->passes;
        diagnostic.safe = a->safe;
        memset(diagnostic.safe, 0, a->count * sizeof(unsigned));
        if (!analyze_ranges(&diagnostic, i))
            error(a->code[start]->token, "precheck analysis limit reached, split the block");
        a->audit_budget = diagnostic.remaining;
        for (size_t pc = body + 1; pc < end; ++pc) {
            Instruction *op = a->code[pc];
            unsigned safe = diagnostic.safe[pc] & ~audit->baseline[pc] & op->reasons &
                            PANIC_MASK & ~(1u << P_PRECHECK);
            if (safe && audit->changed[pc])
                error(op->token, "precheck at line %u invalidated by '%s' at line %u before %s",
                      a->code[start]->token->line, audit->changed[pc]->text,
                      audit->changed[pc]->line, reason_name((Reason)__builtin_ctz(safe)));
        }
    }
    protect_inputs(a, audit, start, body, false);
}

static bool inputs(Program *p, Instance *i) {
    if (p->conformance && p->conformance->target == i && p->proof_report) return false;
    if (!i->caller_count || !i->arguments || i->arguments != i->function->count ||
        i->exported || i->external_variant || i->function->test || i->function->receiver) return false;
    Analysis *a = i->ranges;
    size_t cost = (size_t)i->caller_count * i->arguments;
    if (cost >= a->remaining) return false;
    a->remaining -= cost;
    RangeFact facts[MAX_ARGS];
    for (unsigned k = 0; k < i->caller_count; ++k) {
        Caller call = i->callers[k];
        if (!call.op || !direct(call.op) || !call.op->call_ranges) return false;
        for (int j = 0; j < i->arguments; ++j) {
            RangeFact fact = call.op->call_ranges[j];
            facts[j] = k ? join(facts[j], fact, false) : fact;
        }
    }
    bool changed = false;
    for (int j = 0; j < i->arguments; ++j) {
        RangeFact before = a->input ? a->input[j] : limits_of(i->args[j]);
        if (!same(before, facts[j])) changed = true;
        if (facts[j].length || facts[j].below || facts[j].ceiling) a->straight = false;
        if (facts[j].length) a->observed[facts[j].length] = true;
        if (facts[j].below) a->observed[facts[j].below] = true;
        if (facts[j].ceiling) a->observed[facts[j].ceiling] = true;
    }
    if (changed) {
        size_t bytes = (size_t)i->arguments * sizeof(RangeFact);
        if (!a->input) a->input = allocate(bytes);
        memcpy(a->input, facts, bytes);
    }
    return changed;
}

typedef struct {
    Instance **instances;
    size_t count;
} Queue;

static void schedule(Queue *q, Instance *i) {
    Analysis *a = i->ranges;
    if (!a || a->queued || a->passes >= 8 || !a->remaining) return;
    a->queued = true;
    q->instances[q->count++] = i;
}

static void callers(Queue *q, Instance *i) {
    for (unsigned j = 0; j < i->caller_count; ++j) {
        Caller call = i->callers[j];
        if (!call.op || !direct(call.op) || !call.instance->ranges) continue;
        call.instance->ranges->callee_changed = true;
        schedule(q, call.instance);
    }
}

void propagate_ranges(Program *p) {
    if (!p->proof_budget) return;
    Queue q = {.instances = allocate((size_t)p->instance_count * sizeof(Instance *))};
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->ranges) continue;
        if (i->caller_count && i->arguments) schedule(&q, i);
        if (!same(i->ranges->result, limits_of(i->result))) callers(&q, i);
    }
    while (q.count) {
        Instance *i = q.instances[--q.count];
        Analysis *a = i->ranges;
        a->queued = false;
        if (!inputs(p, i) && !a->callee_changed) continue;
        a->callee_changed = false;
        RangeFact previous = a->result;
        uint64_t started = p->timings ? nanos() : 0;
        if (!analyze_ranges(a, i)) continue;
        if (started) i->checking_ns += nanos() - started;
        if (!same(a->result, previous)) callers(&q, i);
        if (!a->args_changed) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!direct(op) || !op->callee->ranges || !op->call_ranges) continue;
            schedule(&q, op->callee);
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->ranges || !i->ranges->pruned) continue;
        restore_paths(i);
        if (i->reads_cpu) refresh_cpu_reads(i);
    }
}
