#include "quartz.h"
#include "numeric.h"

enum { MAX_TERMS = 512, MAX_SPLITS = 48 };

typedef struct {
    LinearBound integer;
    Operator relation;
} Expr;

typedef struct {
    int slot;
    Expr expr;
} Assignment;

typedef struct {
    unsigned assumptions, variables, terms;
} Mark;

struct QuartzCheck {
    LinearWorkspace workspace;
    LinearBound facts[LINEAR_INPUTS];
    Assignment history[MAX_TERMS];
    int slots[LINEAR_VARIABLES];
    Mark size;
    unsigned remaining;
    size_t exported_bytes;
    Obligation *goal;
    ProofState failure;
    bool export;
};

bool quartz_method(Token *t) {
    return is(t, "auto") || is(t, "omega") || is(t, "linarith") || is(t, "decide") ||
           is(t, "norm_num") || is(t, "positivity") || is(t, "hole");
}

static void observe(Obligation *goal, ProofFrame frame, int slot) {
    if (slot < 1 || slot >= goal->base) return;
    QuartzClause *q = goal->quartz;
    for (unsigned j = 0; j < q->count; ++j)
        if (q->input[j].slot == slot) return;
    if (q->count < LINEAR_VARIABLES)
        q->input[q->count++] = (QuartzInput){slot, frame.values[slot]};
}

void quartz_observe(Obligation *goal, ProofFrame frame) {
    QuartzClause *q = goal->quartz;
    q->count = 0;
    if (q->derivation) goal = q->derivation;
    for (Instruction *op = goal->first; op; op = op->next) {
        observe(goal, frame, op->a);
        observe(goal, frame, op->b);
    }
    observe(goal, frame, goal->result);
    q->observed = true;
}

static bool failed(QuartzCheck *c, ProofState state) {
    c->failure = state;
    return false;
}

static bool step(QuartzCheck *c, unsigned cost) {
    if (c->remaining < cost) return failed(c, EXHAUSTED_GOAL);
    c->remaining -= cost;
    return true;
}

static bool premise(QuartzCheck *c, LinearBound fact) {
    if (c->size.assumptions >= LINEAR_INPUTS) return failed(c, EXHAUSTED_GOAL);
    c->facts[c->size.assumptions++] = fact;
    return true;
}

static void evidence(QuartzCheck *c) {
    QuartzClause *q = c->goal->quartz;
    LinearProof *term = &c->workspace.proof;
    ++q->witnesses;
    q->steps += term->count + 1;
    if (!c->export) return;
    size_t used = sizeof(QuartzWitness) + (c->size.assumptions + term->count) * sizeof(LinearBound)
                  + term->count * sizeof(LinearRule);
    if (used > (64u << 20) - c->exported_bytes) error(c->goal->site, "Lean proof export exceeds memory limit");
    c->exported_bytes += used;
    QuartzWitness *w = allocate(sizeof(*w));
    w->inputs = c->size.assumptions;
    w->variables = c->size.variables;
    w->steps = term->count;
    w->result = term->result;
    size_t bytes = (w->inputs + w->steps) * sizeof(*w->facts);
    w->facts = allocate(bytes);
    memcpy(w->facts, c->workspace.rows, bytes);
    if (w->steps) {
        w->rules = allocate(w->steps * sizeof(*w->rules));
        memcpy(w->rules, term->steps, w->steps * sizeof(*w->rules));
    }
    if (q->last) q->last->next = w;
    else q->proof = w;
    q->last = w;
}

static bool refute(QuartzCheck *c) {
    unsigned n = c->size.assumptions;
    if (!linear_search(c->facts, n, &c->workspace, &c->remaining))
        return failed(c, c->remaining ? OPEN_GOAL : EXHAUSTED_GOAL);
    if (!linear_check(c->facts, n, &c->workspace.proof, c->workspace.rows, &c->remaining))
        return failed(c, c->remaining <= c->workspace.proof.count ? EXHAUSTED_GOAL : OPEN_GOAL);
    evidence(c);
    return true;
}

static bool affine(QuartzCheck *c, LinearBound *out, const LinearBound *a, int64_t k,
                   const LinearBound *b, int64_t l) {
    LinearBound value = {0};
    for (unsigned j = 0; j < c->size.variables; ++j) {
        __int128_t x = (__int128_t)a->coefficient[j] * k;
        __int128_t y = (__int128_t)b->coefficient[j] * l;
        __int128_t r;
        if (__builtin_add_overflow(x, y, &r) || r < INT64_MIN || r > INT64_MAX)
            return failed(c, QUARTZ_UNSUPPORTED);
        value.coefficient[j] = (int64_t)r;
    }
    __int128_t x, y;
    if (__builtin_mul_overflow(a->limit, (__int128_t)k, &x) ||
        __builtin_mul_overflow(b->limit, (__int128_t)l, &y) ||
        __builtin_add_overflow(x, y, &value.limit)) return failed(c, QUARTZ_UNSUPPORTED);
    *out = value;
    return true;
}

static const Operator negated[] = {[EQ] = NE, [NE] = EQ, [LT] = GE, [LE] = GT, [GT] = LE, [GE] = LT};

static bool assume(QuartzCheck *c, Expr expr) {
    Operator relation = expr.relation;
    if (relation == EQ) {
        expr.relation = LE;
        if (!assume(c, expr)) return false;
        relation = GE;
    }
    if (relation == GE || relation == GT) {
        if (!affine(c, &expr.integer, &expr.integer, -1, &expr.integer, 0)) return false;
    } else if (relation != LE && relation != LT) return failed(c, QUARTZ_UNSUPPORTED);
    if ((relation == LT || relation == GT) &&
        __builtin_sub_overflow(expr.integer.limit, 1, &expr.integer.limit)) return failed(c, QUARTZ_UNSUPPORTED);
    return premise(c, expr.integer);
}

static bool prove(QuartzCheck *c, Expr expr) {
    if (expr.relation == EQ) {
        expr.relation = LE;
        if (!prove(c, expr)) return false;
        expr.relation = GE;
    }
    unsigned saved = c->size.assumptions;
    expr.relation = negated[expr.relation];
    if (!assume(c, expr) || !refute(c)) return false;
    c->size.assumptions = saved;
    return true;
}

static bool fits(QuartzCheck *c, Expr expr, Type type) {
    if (expr.relation != POS || !representable(type)) return failed(c, QUARTZ_UNSUPPORTED);
    RangeFact limits = limits_of(type);
    __int128_t original = expr.integer.limit;
    expr.relation = LE;
    if (__builtin_add_overflow(original, limits.hi, &expr.integer.limit)) return failed(c, QUARTZ_UNSUPPORTED);
    if (!prove(c, expr)) {
        if (c->failure == OPEN_GOAL) c->failure = type & WRAP ? QUARTZ_UNSUPPORTED : UNDEFINED_GOAL;
        return false;
    }
    expr.relation = GE;
    if (__builtin_add_overflow(original, limits.lo, &expr.integer.limit)) return failed(c, QUARTZ_UNSUPPORTED);
    if (!prove(c, expr)) {
        if (c->failure == OPEN_GOAL) c->failure = type & WRAP ? QUARTZ_UNSUPPORTED : UNDEFINED_GOAL;
        return false;
    }
    return true;
}

static RangeFact range(QuartzCheck *c, int slot, Type type) {
    QuartzClause *q = c->goal->quartz;
    RangeFact full = limits_of(type);
    if (q->published) {
        for (unsigned j = 0; j < q->count; ++j)
            if (q->input[j].slot == slot) return bounded_fact(q->input[j].range, full);
    }
    return full;
}

static bool input(QuartzCheck *c, int slot, Type type, Expr *out) {
    if (!representable(type) && unqualified(type) != BOOL) return failed(c, QUARTZ_UNSUPPORTED);
    unsigned index = 0;
    while (index < c->size.variables && c->slots[index] != slot) ++index;
    if (index == LINEAR_VARIABLES) return failed(c, EXHAUSTED_GOAL);
    *out = (Expr){.relation = POS};
    out->integer.coefficient[index] = 1;
    if (index == c->size.variables) {
        c->slots[c->size.variables++] = slot;
        RangeFact r = range(c, slot, type);
        LinearBound lo = {.limit = -(__int128_t)r.lo};
        lo.coefficient[index] = -1;
        LinearBound hi = {.limit = r.hi};
        hi.coefficient[index] = 1;
        if (!premise(c, lo) || !premise(c, hi)) return false;
    }
    return true;
}

static bool value(QuartzCheck *c, int slot, Type type, Expr *out) {
    if (slot <= 0 || slot >= c->goal->limit) return failed(c, QUARTZ_UNSUPPORTED);
    if (slot < c->goal->base) return input(c, slot, type, out);
    for (unsigned i = c->size.terms; i; --i) {
        Assignment *store = &c->history[i - 1];
        if (store->slot == slot) {
            *out = store->expr;
            return true;
        }
    }
    return failed(c, QUARTZ_UNSUPPORTED);
}

static bool predicate(QuartzCheck *c, int slot, Expr *out) {
    if (!value(c, slot, BOOL, out)) return false;
    if (out->relation == POS) out->relation = NE;
    return true;
}

static bool compare(QuartzCheck *c, Instruction *op, Expr *out) {
    Operator relation = (op->imm >> 8) & 255;
    Type type = op->imm & 255;
    if ((unqualified(type) != BOOL && !representable(type)) || relation < EQ || relation > GE)
        return failed(c, QUARTZ_UNSUPPORTED);
    Expr a, b;
    if (!value(c, op->a, type, &a) || !value(c, op->b, type, &b)) return false;
    if (a.relation != POS || b.relation != POS) return failed(c, QUARTZ_UNSUPPORTED);
    out->relation = relation;
    return affine(c, &out->integer, &a.integer, 1, &b.integer, -1);
}

static bool constant(const Expr *expr, int64_t *n) {
    for (unsigned j = 0; j < LINEAR_VARIABLES; ++j)
        if (expr->integer.coefficient[j]) return false;
    if (expr->integer.limit < -(__int128_t)INT64_MAX || expr->integer.limit > -(__int128_t)INT64_MIN)
        return false;
    *n = (int64_t)-expr->integer.limit;
    return true;
}

static bool arithmetic(QuartzCheck *c, Instruction *op, Expr *out) {
    Operator kind = op->imm >> 8;
    if (kind == NOT) {
        if (!predicate(c, op->a, out)) return false;
        out->relation = negated[out->relation];
        return true;
    }
    Type type = op->imm & 255;
    if (!representable(type)) return failed(c, QUARTZ_UNSUPPORTED);
    Expr a, b = {.relation = POS};
    if (!value(c, op->a, type, &a)) return false;
    if (kind == POS) {
        *out = a;
        return true;
    }
    if (kind != NEG && !value(c, op->b, type, &b)) return false;
    if (a.relation != POS || b.relation != POS) return failed(c, QUARTZ_UNSUPPORTED);
    int64_t k = 1, l = 0;
    if (kind == ADD) l = 1;
    else if (kind == SUB) l = -1;
    else if (kind == NEG) k = -1;
    else if (kind == MUL) {
        if (!constant(&b, &k)) {
            if (!constant(&a, &l)) return failed(c, QUARTZ_UNSUPPORTED);
            k = 0;
        }
    } else return failed(c, QUARTZ_UNSUPPORTED);
    out->relation = POS;
    if (!affine(c, &out->integer, &a.integer, k, &b.integer, l)) return false;
    return fits(c, *out, type);
}

static bool instruction(QuartzCheck *c, Instruction *op, Expr *out) {
    switch (op->op) {
    case CONSTANT:
        *out = (Expr){.relation = POS, .integer.limit = -(__int128_t)signed_bits(op->imm)};
        return true;
    case COPY:
        if (value_slots(op->imm) != 1) return failed(c, QUARTZ_UNSUPPORTED);
        return value(c, op->a, op->imm, out);
    case LENGTH:
        if (op->a <= 0 || op->a >= c->goal->base) return failed(c, QUARTZ_UNSUPPORTED);
        return input(c, op->a, I32, out);
    case PROOF_OLD:
        return input(c, -op->a, op->imm, out);
    case CONVERT:
        if (!representable(op->imm & 255)) return failed(c, QUARTZ_UNSUPPORTED);
        if (!value(c, op->a, op->imm & 255, out)) return false;
        return fits(c, *out, op->imm >> 8);
    case MATH: return arithmetic(c, op, out);
    case COMPARE: return compare(c, op, out);
    default: return failed(c, QUARTZ_UNSUPPORTED);
    }
}

static bool execute(QuartzCheck *c, Instruction *op, unsigned depth);

static bool branch(QuartzCheck *c, Expr condition, Instruction *next, unsigned depth) {
    if (depth >= MAX_SPLITS || !step(c, 1)) return failed(c, EXHAUSTED_GOAL);
    Mark mark = c->size;
    if (condition.relation == NE) {
        condition.relation = LT;
        if (!branch(c, condition, next, depth + 1)) return false;
        condition.relation = GT;
    }
    if (!assume(c, condition) || !execute(c, next, depth + 1)) return false;
    c->size = mark;
    return true;
}

static bool split(QuartzCheck *c, Instruction *op, Instruction *target, unsigned depth) {
    Expr test;
    if (op->op == IF_COMPARE) {
        if (!compare(c, op, &test)) return false;
    } else {
        if (!predicate(c, op->a, &test)) return false;
        if (op->op == IF_FALSE) test.relation = negated[test.relation];
    }
    if (!branch(c, test, target, depth)) return false;
    test.relation = negated[test.relation];
    return branch(c, test, op->next, depth);
}

static bool execute(QuartzCheck *c, Instruction *op, unsigned depth) {
    for (; op; op = op->next) {
        if (!step(c, 1)) return false;
        if (op->op == LABEL || op->op == READ_BINDING) continue;
        if (op->op == IF_COMPARE || op->op == IF_TRUE || op->op == IF_FALSE || op->op == JUMP) {
            Instruction *target = op->next;
            while (target && (target->op != LABEL || target->target != op->target)) {
                if (!step(c, 1)) return false;
                target = target->next;
            }
            if (!target) return failed(c, QUARTZ_UNSUPPORTED);
            if (op->op != JUMP) return split(c, op, target->next, depth);
            op = target;
            continue;
        }
        if (op->dst < c->goal->base || op->dst >= c->goal->limit) return failed(c, QUARTZ_UNSUPPORTED);
        if (c->size.terms == MAX_TERMS) return failed(c, EXHAUSTED_GOAL);
        Assignment *item = &c->history[c->size.terms];
        if (!instruction(c, op, &item->expr)) return false;
        item->slot = op->dst;
        ++c->size.terms;
    }
    Expr result;
    if (!predicate(c, c->goal->result, &result)) return false;
    return prove(c, result);
}

static bool conditions(QuartzCheck *c, unsigned index) {
    QuartzClause *q = c->goal->quartz;
    if (!q->published || index == q->guards) return execute(c, c->goal->first, 0);
    QuartzGuard guard = q->guard[index];
    Expr condition;
    if (!compare(c, guard.test, &condition)) return false;
    if (!guard.positive) condition.relation = negated[condition.relation];
    if (condition.relation == NE) {
        Mark saved = c->size;
        condition.relation = LT;
        if (!assume(c, condition) || !conditions(c, index + 1)) return false;
        c->size = saved;
        condition.relation = GT;
    }
    return assume(c, condition) && conditions(c, index + 1);
}

void quartz_check(QuartzCheck **checker, Program *p, Instance *i, Obligation *goal) {
    Token *method = goal->quartz->method;
    if (is(method, "hole")) {
        goal->state = QUARTZ_HOLE;
        return;
    }
    if (goal->quartz->dependency) {
        Instance *source = goal->quartz->dependency->specializations;
        for (Obligation *g = source->proofs; g; g = g->next) {
            if (g->state != QUARTZ_CHECKED) {
                goal->state = OPEN_GOAL;
                return;
            }
        }
    }
    if (goal->state == UNREACHED_GOAL) return;
    if (!*checker) *checker = allocate(sizeof(**checker));
    QuartzCheck *c = *checker;
    c->goal = goal->quartz->derivation ? goal->quartz->derivation : goal;
    c->size = (Mark){0};
    unsigned *remaining = goal->quartz->remaining;
    c->remaining = remaining ? *remaining : c->goal->budget;
    c->export = p->lean_model;
    c->failure = OPEN_GOAL;
    if (is(method, "decide")) {
        ProofState state = quartz_decide(i, goal, &c->remaining);
        if (state == QUARTZ_CHECKED || state == EXHAUSTED_GOAL ||
            (i->function->lemma && state != QUARTZ_UNSUPPORTED)) {
            if (remaining) *remaining = c->remaining;
            goal->state = state;
            return;
        }
    }
    bool valid = conditions(c, 0);
    if (remaining) *remaining = c->remaining;
    if (valid && is(method, "norm_num") && c->size.variables) valid = failed(c, QUARTZ_UNSUPPORTED);
    if (valid) goal->state = QUARTZ_CHECKED;
    else if (goal->state != FALSE_GOAL || c->failure == EXHAUSTED_GOAL) goal->state = c->failure;
}
