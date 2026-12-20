#include "quartz.h"
#include "numeric.h"

enum { FINITE_BITS = 16, FINITE_SLOTS = 512 };

typedef struct {
    uint64_t values[FINITE_SLOTS];
    unsigned stamp[FINITE_SLOTS];
    unsigned generation;
} Frame;

static bool scalar(Type t) {
    return integer(t) || unqualified(t) == BOOL;
}

static bool sample_value(const Frame *frame, int slot, uint64_t *result) {
    if (slot <= 0 || slot >= FINITE_SLOTS || frame->stamp[slot] != frame->generation) return false;
    *result = frame->values[slot];
    return true;
}

static ProofState trial(Frame *frame, Obligation *g, unsigned *budget) {
    for (Instruction *op = g->first; op; op = op->next) {
        if (!*budget) return EXHAUSTED_GOAL;
        --*budget;
        if (op->op == LABEL || op->op == READ_BINDING) continue;
        uint64_t x = 0, y = 0, result = 0;
        if (op->op != CONSTANT && op->op != JUMP && !sample_value(frame, op->a, &x)) return QUARTZ_UNSUPPORTED;
        Type type = op->imm & 255;
        Operator kind = op->imm >> 8 & 255;
        bool branch = false;
        switch (op->op) {
        case CONSTANT: result = op->imm; break;
        case COPY:
            if (!scalar(op->imm)) return QUARTZ_UNSUPPORTED;
            result = x;
            break;
        case MATH:
            if (kind != NOT && (!integer(type) || kind == DIV || kind > POS)) return QUARTZ_UNSUPPORTED;
            if (kind <= BIT_XOR && !sample_value(frame, op->b, &y)) return QUARTZ_UNSUPPORTED;
            if (calculate(type, kind, x, y, &result) != VALID) return UNDEFINED_GOAL;
            break;
        case COMPARE: case IF_COMPARE:
            if (!scalar(type) || kind < EQ || kind > GE || !sample_value(frame, op->b, &y)) return QUARTZ_UNSUPPORTED;
            result = relation(kind, compare_numbers(type, x, y));
            if (op->op == IF_COMPARE) {
                if (!result) continue;
                branch = true;
            }
            break;
        case CONVERT:
            if (!integer(type) || !integer(op->imm >> 8)) return QUARTZ_UNSUPPORTED;
            if (convert_bits(type, op->imm >> 8, x, &result) != VALID) return UNDEFINED_GOAL;
            break;
        case IF_TRUE: case IF_FALSE:
            if (!!x != (op->op == IF_TRUE)) continue;
            branch = true;
            break;
        case JUMP: branch = true; break;
        default: return QUARTZ_UNSUPPORTED;
        }
        if (branch) {
            Label *target = op->target;
            do {
                if (!*budget) return EXHAUSTED_GOAL;
                --*budget;
                op = op->next;
                if (!op) return QUARTZ_UNSUPPORTED;
            } while (op->op != LABEL || op->target != target);
            continue;
        }
        if (op->dst < g->base || op->dst >= g->limit) return QUARTZ_UNSUPPORTED;
        frame->values[op->dst] = result;
        frame->stamp[op->dst] = frame->generation;
    }
    uint64_t result;
    if (!sample_value(frame, g->result, &result)) return QUARTZ_UNSUPPORTED;
    return result == 1 ? QUARTZ_CHECKED : OPEN_GOAL;
}

ProofState quartz_decide(Instance *i, Obligation *g, unsigned *budget) {
    if (i->arguments != i->function->count || i->arguments > FINITE_BITS ||
        g->base <= i->arguments || g->limit > FINITE_SLOTS) return QUARTZ_UNSUPPORTED;
    unsigned bits = 0;
    for (int j = 0; j < i->arguments; ++j) {
        Type t = i->args[j];
        if (!scalar(t)) return QUARTZ_UNSUPPORTED;
        bits += integer(t) ? width(t) : 1;
        if (bits > FINITE_BITS) return QUARTZ_UNSUPPORTED;
    }
    unsigned count = 1u << bits;
    Frame frame = {0};
    for (unsigned n = 0; n < count; ++n) {
        unsigned packed = n;
        frame.generation = n + 1;
        for (int j = 0; j < i->arguments; ++j) {
            Type t = i->args[j];
            frame.values[j + 1] = integer(t) ? normalize(t, packed) : packed & 1;
            frame.stamp[j + 1] = frame.generation;
            packed >>= integer(t) ? width(t) : 1;
        }
        ProofState state = trial(&frame, g, budget);
        if (state == QUARTZ_CHECKED) continue;
        if (i->function->lemma && i->arguments && (state == OPEN_GOAL || state == UNDEFINED_GOAL)) {
            size_t bytes = (size_t)i->arguments * sizeof(uint64_t);
            g->quartz->counterexample = allocate(bytes);
            __builtin_memcpy(g->quartz->counterexample, frame.values + 1, bytes);
        }
        return state;
    }
    g->quartz->cases = count;
    return QUARTZ_CHECKED;
}
