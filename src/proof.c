#include "proof.h"
#include "quartz.h"
#include "numeric.h"

static ProofValue read_value(const Obligation *g, ProofFrame frame, int slot) {
    if (slot <= 0 || slot >= g->limit) return (ProofValue){unconstrained(), 0};
    if (slot < g->base) return (ProofValue){frame.values[slot], slot};
    return frame.locals[slot - g->base];
}

static ProofValue initial(ProofFrame frame, Instruction *op) {
    Instance *i = frame.instance;
    if (op->a <= 0 || op->a > i->arguments || i->arguments != i->function->count)
        return (ProofValue){unconstrained(), 0};
    if (!frame.changed[op->a]) return (ProofValue){frame.values[op->a], op->a};
    RangeFact fact = frame.inputs ? frame.inputs[op->a - 1] : limits_of(op->imm);
    return (ProofValue){interval(fact.lo, fact.hi), -op->a};
}

static unsigned compare(Instruction *op, ProofValue a, ProofValue b) {
    RangeFact values[] = {unconstrained(), a.range, b.range};
    Instruction test = {.a = 1, .b = a.source && a.source == b.source ? 1 : 2, .imm = op->imm};
    return comparison_paths(values, &test);
}

static int truth(RangeFact range) {
    if (range.lo == 1 && range.hi == 1) return 1;
    if (!range.lo && !range.hi) return 0;
    return -1;
}

static unsigned paths(Instruction *op, ProofValue a, ProofValue b) {
    if (op->op == JUMP) return ONLY_JUMP;
    if (op->op == IF_COMPARE) return compare(op, a, b);
    int result = truth(a.range);
    if (result == -1) return BOTH_PATHS;
    return (op->op == IF_TRUE) == (result != 0) ? ONLY_JUMP : ONLY_NEXT;
}

ProofState assess(Obligation *goal, ProofFrame frame) {
    unsigned remaining = goal->budget;
    if (goal->quartz) quartz_observe(goal, frame);
    for (int k = 0; k < goal->limit - goal->base; ++k)
        frame.locals[k] = (ProofValue){unconstrained(), 0};
    for (Instruction *op = goal->first; op; op = op->next) {
        if (!remaining--) return EXHAUSTED_GOAL;
        if (op->op == READ_BINDING || op->op == LABEL) continue;
        ProofValue a = read_value(goal, frame, op->a), b = read_value(goal, frame, op->b);
        if (op->op == IF_TRUE || op->op == IF_FALSE || op->op == IF_COMPARE || op->op == JUMP) {
            unsigned direction = paths(op, a, b);
            if (direction == BOTH_PATHS) return OPEN_GOAL;
            if (direction == ONLY_NEXT) continue;
            Label *target = op->target;
            do {
                if (!remaining--) return EXHAUSTED_GOAL;
                op = op->next;
                if (!op) return OPEN_GOAL;
            } while (op->op != LABEL || op->target != target);
            continue;
        }
        if (op->dst < goal->base || op->dst >= goal->limit) return OPEN_GOAL;
        ProofValue value = {.source = op->dst};
        unsigned safe = 0;
        switch (op->op) {
        case CONSTANT: case TEXT: case TEXT16:
            value.range = interval(signed_bits(op->imm), signed_bits(op->imm));
            break;
        case PROOF_OLD: value = initial(frame, op); break;
        case LENGTH:
            value.range = interval(a.range.lo > 0 ? a.range.lo : 0, a.range.hi < INT32_MAX ? a.range.hi : INT32_MAX);
            if (value.range.lo > value.range.hi) return OPEN_GOAL;
            if (a.source > 0) value.range.length = (uint16_t)a.source;
            break;
        case COPY:
            if (value_slots(op->imm) != 1) return OPEN_GOAL;
            value = a;
            break;
        case CONVERT:
            value.range = range_convert(op, a.range, &safe);
            if (safe & (1u << P_CAST)) value.source = a.source;
            break;
        case MATH:
            if ((op->imm >> 8) == NOT) {
                int result = truth(a.range);
                value.range = result < 0 ? interval(0, 1) : interval(!result, !result);
            } else value.range = range_math(op, a.range, b.range, &safe);
            break;
        case COMPARE: {
            unsigned direction = compare(op, a, b);
            value.range = interval(direction == ONLY_JUMP, direction != ONLY_NEXT);
            break;
        }
        default: return OPEN_GOAL;
        }
        if (op->reasons & ~safe) return UNDEFINED_GOAL;
        frame.locals[op->dst - goal->base] = value;
    }
    int result = truth(read_value(goal, frame, goal->result).range);
    return result < 0 ? OPEN_GOAL : result ? RANGE_CHECKED : FALSE_GOAL;
}

void check_obligations(Program *p) {
    QuartzCheck *checker = NULL;
    for (Instance *i = first_proof(p); i; i = next_proof(p, i)) {
        bool blocked = false;
        Instruction *current = i->first;
        size_t at = 0;
        for (Obligation *g = i->proofs; g; g = g->next) {
            while (current && at < g->pc) {
                ++at;
                current = current->next;
            }
            if (current && current->inactive) g->state = UNREACHED_GOAL;
            if (blocked) g->state = OPEN_GOAL;
            else if (g->quartz) quartz_check(&checker, p, i, g);
            if (i->function->lemma && g->state != QUARTZ_CHECKED) blocked = true;
            if (p->proof_report) continue;
            switch (g->state) {
            case TRUE_CONSTANT: case RANGE_CHECKED: case UNREACHED_GOAL: case QUARTZ_CHECKED: break;
            case QUARTZ_HOLE: error(g->quartz->method, "proof hole leaves this goal open");
            case QUARTZ_UNSUPPORTED: error(g->quartz->method, "unsupported input for Quartz tactic '%s'", g->quartz->method->text);
            case FALSE_GOAL:
                if (g->unproven) error(g->site, "%s", g->unproven);
                error(g->site, "proof-only clause is false");
            case UNDEFINED_GOAL:
                if (g->unproven) error(g->site, "%s", g->unproven);
                error(g->site, "unresolved proof-only clause, predicate may fail");
            case EXHAUSTED_GOAL: error(g->site, "proof budget exhausted, unresolved proof-only clause");
            case OPEN_GOAL:
                if (g->quartz)
                    error(g->quartz->method, "this step does not follow by %s, check the bounds in the goal",
                          g->quartz->method->text);
                if (g->unproven) error(g->site, "%s", g->unproven);
                error(g->site, "unresolved proof-only clause, provide a provable bound or a constant expression");
            }
        }
    }
}
