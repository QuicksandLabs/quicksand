#include "check.h"
#include "range.h"
#include "outcomes.h"

static void fail_precheck(Check *s, Token *site) {
    Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
    fail->reasons = 1u << P_PRECHECK;
    fallible(s, fail, PANIC);
}

static void require_option(Check *s, Token *site, Node *part) {
    emit(s, part->name, CHECK_SCOPE, 0, 0, 0, CHECK_OPTION);
    Label *outer = s->handler, *present = label(), *absent = label();
    unsigned handled = s->handled;
    open_handler(s, NULL, label(), ABSENT_MASK);
    Ref payload = value(s, part->a, UNKNOWN);
    jump(s, site, JUMP, 0, present);
    bind_label(s, s->handler);
    s->instance->last->token = part->name;
    s->handler = outer;
    s->handled = handled;
    jump(s, site, IF_TAG, NONE, absent);
    jump(s, site, PROPAGATE, 0, outer);
    bind_label(s, absent);
    emit(s, site, CATCH, 0, 0, 0, 0);
    fail_precheck(s, site);
    bind_label(s, present);
    move_resource(s, part->name, payload);
    Ref bound = reference(slots(s, part->name, value_slots(payload.type)), payload.type);
    emit(s, part->name, COPY, bound.slot, payload.slot, 0, payload.type);
    declare(s, part->name, bound, true);
    acquire_resource(s, part->name, bound, false);
}

bool precheck(Check *s, Node *n) {
    Variable *scope = s->vars;
    Instruction *start = emit(s, n->token, CHECK_SCOPE, 0, 0, 0, CHECK_START);
    int locals = s->instance->slots;
    for (Node *part = n->a; part; part = part->next) {
        if (part->name) {
            require_option(s, n->token, part);
            continue;
        }
        Ref condition = predicate(s, part->a);
        if (condition.known && condition.bits) continue;
        Label *passed = label();
        jump_predicate(s, n->token, IF_TRUE, part->a, condition, passed, 0);
        fail_precheck(s, n->token);
        bind_label(s, passed);
    }
    Instruction *limit = s->instance->last;
    for (Instruction *op = start; op != limit; ) {
        op = op->next;
        if (op->op == READ_BINDING && op->a > 0 && op->a < locals)
            emit(s, op->token, CHECK_SCOPE, 0, 0, 0, CHECK_HOLD | ((uint64_t)op->a << 8));
    }
    emit(s, n->token, CHECK_SCOPE, 0, 0, 0, CHECK_BODY);
    bool exits = statement(s, n->b);
    emit(s, n->token, CHECK_SCOPE, 0, 0, 0, CHECK_END);
    leave(s, scope);
    return exits;
}

static void check_option(Instruction *begin) {
    Instruction *end = begin->next;
    while (end && !(end->op == LABEL && end->token == begin->token)) end = end->next;
    if (!end) fatal("missing precheck option handler");
    for (Instruction *op = begin->next; op != end; op = op->next) {
        if (op->target != end->target) continue;
        if (op->reasons & ABSENT_MASK) return;
        if (op->op == INVOKE && (op->callee->function->outcomes & NONE)) return;
    }
    error(begin->token, "precheck binding requires an optional value");
}

void check_prechecks(Program *p, Instance *i) {
    typedef struct ScopeCheck {
        Token *site;
        size_t header, body;
        bool covered;
        struct ScopeCheck *previous;
    } ScopeCheck;
    ScopeCheck *scope = NULL;
    size_t pc = 0;
    for (Instruction *op = i->first; op; op = op->next, ++pc) {
        if (op->op == CHECK_SCOPE) {
            if (op->imm == CHECK_START) {
                ScopeCheck *next = allocate(sizeof(ScopeCheck));
                next->site = op->token;
                next->header = pc;
                next->previous = scope;
                scope = next;
            } else if (!scope) fatal("missing precheck scope");
            else if (op->imm == CHECK_OPTION) {
                check_option(op);
                scope->covered = true;
            } else if (op->imm == CHECK_BODY) scope->body = pc;
            else if (op->imm == CHECK_END) {
                validate_window(i, scope->header, scope->body, pc);
                if (!scope->covered) warning(p, scope->site, "precheck does not cover a check");
                scope = scope->previous;
            }
        } else if (scope && scope->body && (op->discharged || op->op == INVOKE)) scope->covered = true;
    }
    if (scope) fatal("unclosed precheck scope");
}
