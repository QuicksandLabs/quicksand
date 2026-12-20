#include "check.h"
#include "native_ops.h"
#include "rows.h"

typedef struct Term {
    Token *site;
    Instruction *first, *last;
    Ref value;
    int low;
    struct Term *next;
} Term;

typedef struct Motion {
    Term *terms, *guard;
    Instruction *frontier, *test, *before_test;
    Node *condition;
    bool matched, blocked, rotate;
} Motion;

static bool scalar(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static bool pure(Instruction *op, bool reaches) {
    if (op->target || (!reaches && (op->reasons || op->form))) return false;
    if (movable(op)) return true;
    switch (op->op) {
    case MATH: case CONVERT: case INTRINSIC: case POWER_MOD:
        return reaches && scalar(op->imm & 255);
    case GET: return reaches && scalar(element(instruction_type(op->imm)));
    default: return false;
    }
}

static bool reaches_term(Loop *loop, Instruction *first) {
    Motion *m = loop->motion;
    if (m->blocked) return false;
    if (!m->frontier) m->frontier = loop->header;
    while (m->frontier->next != first) {
        Instruction *op = m->frontier->next;
        if (!op) fatal("invalid loop preheader");
        Node *n = loop->node;
        if (!m->test && (n->kind == WHILE || n->kind == FOR) && n->b && !n->invariants &&
            op->target == loop->end && !op->fixed_condition && !compound_condition(n->b) &&
            (op->op == IF_FALSE || op->op == IF_COMPARE)) {
            m->test = m->frontier = op;
            continue;
        }
        bool local = op->dst >= loop->header->target->first_slot;
        if ((op->dst && !local) || (!movable(op) && !(op->op == WRITE_BINDING && local && !op->a))) {
            m->blocked = true;
            return false;
        }
        m->frontier = op;
    }
    return true;
}

static void retain_reads(Instance *fn, Instruction *before) {
    Instruction *op = before->next;
    fn->last = before;
    for (; op; op = op->next) {
        if (op->op != READ_BINDING) continue;
        Instruction *read = allocate(sizeof(*read));
        *read = *op;
        fn->last->next = read;
        fn->last = read;
    }
    fn->last->next = NULL;
}

static Term *term(Check *s, Loop *loop, Node *n, Type expected, bool guard) {
    if (!loop->motion) loop->motion = allocate(sizeof(Motion));
    Motion *m = loop->motion;
    Instance *fn = s->instance;
    Term *t = allocate(sizeof(Term));
    *t = (Term){.site = n->token, .low = fn->slots, .next = m->terms};
    Instruction *before = fn->last;
    s->lifting = true;
    Ref value = guard ? predicate(s, n->a) : expression(s, n->a, expected);
    s->lifting = false;
    if (!scalar(value.type)) error(n->token, "hoist requires a scalar expression");
    if (value.slot < t->low) {
        int dst = slots(s, n->token, 1);
        emit(s, n->token, COPY, dst, value.slot, 0, value.type);
        value.slot = dst;
    }
    t->first = before ? before->next : fn->first;
    t->last = fn->last;
    if (!t->first || !value.slot) error(n->token, "a loop invariant needs a materialized result");
    bool reaches = !guard && reaches_term(loop, t->first);
    for (Instruction *op = t->first; op; op = op->next) {
        if (!pure(op, reaches) || (op->dst && op->dst < t->low))
            error(op->token, "%s requires a pure expression without speculative failures", n->token->text);
        if (!guard && (op->profile != loop->header->profile || op->encoding != loop->header->encoding))
            error(op->token, "hoist cannot cross a target or encoding boundary");
        if (reaches && m->test && !m->rotate && !pure(op, false)) {
            m->rotate = true;
            m->before_test = loop->prologue;
        }
    }
    if (!guard) {
        retain_reads(fn, before);
        if (loop->prologue) loop->prologue->next = t->first;
        else fn->first = t->first;
        t->last->next = loop->header;
        loop->prologue = t->last;
        loop->header->target->hoist = true;
        loop->header->token = loop->node->token;
    }
    m->terms = t;
    t->value = value;
    return t;
}

Ref hoist_expression(Check *s, Node *n, Type expected) {
    Loop *loop = s->loop;
    if (s->lifting || !loop || !loop->header || s->comptime_budget || s->unevaluated || s->contract)
        error(n->token, "hoist requires an expression inside a runtime loop");
    return term(s, loop, n, expected, false)->value;
}

void loop_header(Check *s, Loop *loop, Label *start) {
    Node *guard = s->switching;
    if (guard && guard->b == loop->node) {
        Term *t = term(s, loop, guard, BOOL, true);
        loop->motion->guard = t;
        loop->motion->condition = guard->a;
        start->switch_slot = (uint16_t)t->value.slot;
    }
    loop->prologue = s->instance->last;
    bind_label(s, start);
    loop->header = s->instance->last;
}

static bool same_token(Token *a, Token *b) {
    return a == b || (a && b && a->kind == b->kind && a->length == b->length &&
                      !memcmp(a->text, b->text, a->length));
}

static bool matches(Node *a, Node *b) {
    for (; a && b; a = a->next, b = b->next) {
        if (a->kind != b->kind || a->mode != b->mode || a->type != b->type ||
            !same_token(a->token, b->token) || !same_token(a->name, b->name) ||
            !matches(a->a, b->a) || !matches(a->b, b->b) || !matches(a->c, b->c) ||
            !matches(a->d, b->d) || !matches(a->bound, b->bound)) return false;
    }
    return !a && !b;
}

static int argument(int slot, int low) {
    return slot < low ? slot : low - slot - 1;
}

bool switched_condition(Check *s, Node *n, Ref *test) {
    Motion *m = s->loop->motion;
    if (!m->guard || s->lifting || !matches(m->condition, n)) return false;
    Instruction *before = s->instance->last;
    int low = s->instance->slots;
    s->lifting = true;
    Ref flag = predicate(s, n);
    s->lifting = false;
    if (flag.slot < low) {
        int dst = slots(s, n->token, 1);
        emit(s, n->token, COPY, dst, flag.slot, 0, flag.type);
        flag.slot = dst;
    }
    Instruction *previous = m->guard->first;
    for (Instruction *op = before->next; op; op = op->next, previous = previous->next) {
        int origin = m->guard->low;
        if ((previous == m->guard->last) != !op->next || previous->op != op->op || previous->imm != op->imm ||
            previous->profile != op->profile || previous->encoding != op->encoding || previous->form != op->form ||
            argument(previous->a, origin) != argument(op->a, low) ||
            argument(previous->b, origin) != argument(op->b, low) ||
            argument(previous->c, origin) != argument(op->c, low) ||
            argument(previous->dst, origin) != argument(op->dst, low) || !pure(op, false))
            error(n->token, "unswitch condition resolves differently inside the loop");
    }
    if (!before->next || argument(flag.slot, low) != argument(m->guard->value.slot, m->guard->low))
        error(n->token, "unswitch result differs inside the loop");
    retain_reads(s->instance, before);
    *test = m->guard->value;
    m->matched = true;
    return true;
}

static int outputs(Instruction *op) {
    if (op->op == INVOKE || thread_edge(op)) return call_outputs(op);
    if (op->op == COPY || op->op == OPEN_VIEW) return value_slots(op->imm);
    if (row_operation(op)) return row_slots(op, 0);
    if (vector_op(op)) return vector_slots(op, 0);
    if (op->op == DB_READ || op->op == DB_OPEN) return (int)op->imm;
    return 1;
}

static void guard_first_iteration(Check *s, Loop *loop) {
    Instance *fn = s->instance;
    Motion *m = loop->motion;
    Instruction **entry = m->before_test ? &m->before_test->next : &fn->first;
    Instruction *first = loop->header->next;
    Instruction *prelude = *entry;
    for (Instruction *op = first;; op = op->next) {
        Instruction *copy = allocate(sizeof(*copy));
        *copy = *op;
        if (s->program->coverage) {
            copy->test_copy = true;
            copy->test_origin = op;
        }
        *entry = copy;
        entry = &copy->next;
        if (op == m->test) break;
    }
    *entry = prelude;
    loop->header->next = m->test->next;
    Instruction *step = loop->header;
    while (step->next != fn->last) step = step->next;
    step->next = first;
    m->test->next = fn->last;
}

void check_motion(Check *s, Loop *loop) {
    Motion *m = loop->motion;
    if (m->guard && !m->matched)
        error(m->guard->site, "unswitch needs a matching branch condition in this loop");
    int limit = loop->header->target->first_slot;
    uint64_t writes[(MAX_SLOTS + 63) / 64] = {0};
    unsigned work = 0;
    if (s->instance->pointers) {
        for (Instruction *op = s->instance->first; op; op = op->next) {
            if ((op->op != POINTER_ADDRESS && op->op != POINTER_VIEW) || op->a >= limit) continue;
            int width = op->op == POINTER_VIEW ? 1 : value_slots(op->imm);
            if ((work += (unsigned)width) > MAX_TOKENS)
                error(op->token, "loop mutation analysis limit reached, simplify the loop");
            for (int j = op->a; j < op->a + width; ++j) writes[j / 64] |= UINT64_C(1) << (j % 64);
        }
    }
    for (Instruction *op = loop->header->next; op; op = op->next) {
        if ((op->op == ATOMIC_OP || op->op == ATOMIC_ADDRESS) && op->c && op->c < limit)
            writes[op->c / 64] |= UINT64_C(1) << (op->c % 64);
        if (!op->dst || op->dst >= limit) continue;
        int past = op->dst + outputs(op);
        if (past > s->instance->slots) fatal("invalid loop write");
        if ((work += (unsigned)(past - op->dst)) > MAX_TOKENS)
            error(op->token, "loop mutation analysis limit reached, simplify the loop");
        for (int j = op->dst; j < past; ++j) writes[j / 64] |= UINT64_C(1) << (j % 64);
    }
    for (Term *t = m->terms; t; t = t->next) {
        for (Instruction *op = t->first;; op = op->next) {
            int inputs[] = {op->a, op->b, op->c};
            for (unsigned j = 0; j < 3; ++j) {
                int slot = inputs[j];
                if (!slot || slot >= t->low) continue;
                if (slot >= limit || (writes[slot / 64] & (UINT64_C(1) << (slot % 64))))
                    error(op->token, "%s input is defined or changed in this loop", t->site->text);
            }
            if (op == t->last) break;
        }
    }
    if (m->rotate) guard_first_iteration(s, loop);
}
