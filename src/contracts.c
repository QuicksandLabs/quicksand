#include "check.h"
#include "proof.h"
#include "lean.h"
#include "quartz.h"

static void prove(Check *s, Node *clause, Token *site, const char *unproven) {
    Instance *owner = s->instance;
    Instance scratch = {
        .function = owner->function, .slots = owner->slots, .arguments = owner->arguments,
        .args = owner->args, .context = owner->context, .profile = owner->profile
    };
    Check check = *s;
    check.instance = &scratch;
    check.handler = NULL;
    check.handled = 0;
    check.typed_handled = (OutcomeRow){0};
    check.proving = true;
    check.proof_remaining = clause->kind == ASSERT && clause->b ? s->program->written_budget : s->program->proof_budget;
    Ref result = predicate(&check, clause->a);
    Obligation *goal = allocate(sizeof(Obligation));
    *goal = (Obligation){
        .clause = clause, .site = site, .first = scratch.first, .base = owner->slots, .limit = scratch.slots,
        .result = result.slot, .reason = s->contract, .unproven = unproven, .budget = check.proof_remaining,
        .next = owner->proofs
    };
    if (clause->kind == ASSERT && clause->b) {
        goal->quartz = allocate(sizeof(QuartzClause));
        goal->quartz->method = clause->b->token;
        if (clause->b->kind == CALL) quartz_use(s, goal);
    }
    goal->constant = result.known && !scratch.reason_mask && !(goal->quartz && goal->quartz->derivation);
    if (goal->constant) goal->state = result.bits ? TRUE_CONSTANT : FALSE_GOAL;
    owner->proofs = goal;
    emit(s, site, PROOF_SITE, 0, 0, 0, 0)->obligation = goal;
    Instruction *reads = goal->quartz && goal->quartz->derivation ? goal->quartz->derivation->first : scratch.first;
    for (Instruction *i = reads; i; i = i->next) {
        if (i->op == READ_BINDING && i->a < s->instance->slots)
            emit(s, i->token, READ_BINDING, 0, i->a, 0, i->imm);
    }
}

static void clause_at(Check *s, Node *clause, Reason reason, Token *site, bool constant, const char *violation,
                      Token *failing) {
    Reason previous = s->contract;
    s->contract = reason;
    if (clause->mode) prove(s, clause, site, violation);
    else {
        bool compound = !constant && compound_condition(clause->a);
        Label *passed = label();
        Ref cond = compound ? branch_condition(s, clause->token, IF_TRUE, clause->a, passed, 0) :
                              predicate(s, clause->a);
        if (constant && cond.known && !cond.bits && !s->unevaluated) {
            if (violation) error(site, "%s", violation);
            error(site, "constant construction violates the invariant at line %u", clause->token->line);
        }
        Instruction *fail = NULL;
        if (!cond.known || !cond.bits) {
            if (!compound) jump(s, clause->token, IF_TRUE, cond.slot, passed);
            fail = emit(s, failing ? failing : clause->token, FAIL, 0, 0, 0, 0);
            fail->reasons = 1u << reason;
            fallible(s, fail, PANIC);
        }
        if (compound || fail || s->program->lean_model) bind_label(s, passed);
        if (s->program->lean_model) {
            LeanCondition *condition = allocate(sizeof(*condition));
            Instruction *success = s->instance->last;
            *condition = (LeanCondition){.site = site, .passed = success, .failed = fail, .reason = reason};
            success->lean_condition = condition;
            if (fail) fail->lean_condition = condition;
        }
    }
    s->contract = previous;
}

void check_clause(Check *s, Node *clause, Reason reason) {
    clause_at(s, clause, reason, clause->token, false, NULL, NULL);
}

void check_invariant(Check *s, Node *clause, Token *site, bool constant) {
    clause_at(s, clause, P_INVARIANT, site, constant, NULL, NULL);
}

void check_refinement(Check *s, Node *clause, Token *site, bool constant, const char *violation) {
    clause_at(s, clause, P_INVARIANT, site, constant, violation, site);
}

void check_preconditions(Check *s, Function *f, Token *caller) {
    for (Node *n = f->contracts; n; n = n->next) {
        if (is(n->token, "requires") && n->mode == (caller != NULL))
            clause_at(s, n, P_PRE, caller ? caller : n->token, false, NULL, NULL);
    }
}

void check_function_postconditions(Check *s, Function *f, Ref result) {
    if (!f->contracts) return;
    Check post = *s;
    post.vars = s->parameters;
    post.result = result;
    post.handler = NULL;
    post.handled = 0;
    post.typed_handled = (OutcomeRow){0};
    for (Node *n = f->contracts; n; n = n->next) {
        if (is(n->token, "ensures")) check_clause(&post, n, P_POST);
    }
}

void check_postconditions(Check *s, Ref result) {
    if (!s->instance->function->contracts) return;
    Check post = *s;
    post.vars = s->parameters;
    if (post.vars && post.vars->output && result.slot != s->instance->arguments + 1) {
        Variable **tail = &post.vars;
        int offset = result.slot - (s->instance->arguments + 1);
        for (Variable *v = s->parameters; v && v->output; v = v->next) {
            *tail = allocate(sizeof(Variable));
            **tail = *v;
            (*tail)->ref.slot += offset;
            tail = &(*tail)->next;
        }
        post.parameters = post.vars;
    }
    post.result = result;
    post.handler = NULL;
    post.handled = 0;
    post.typed_handled = (OutcomeRow){0};
    for (Node *n = s->instance->function->contracts; n; n = n->next) {
        if (is(n->token, "ensures")) check_clause(&post, n, P_POST);
    }
}

void invariants(Check *s, Node *loop) {
    for (Node *n = loop->invariants; n; n = n->next) check_clause(s, n, P_INVARIANT);
}

Ref old_value(Check *s, Node *n) {
    if (s->contract != P_POST) error(n->token, "old is only valid in a postcondition");
    if (!n->b || n->b->next || n->b->name || n->b->a->kind != IDENT)
        error(n->token, "old requires one parameter name");
    Token *name = n->b->a->token;
    for (Variable *v = s->parameters; v; v = v->next) {
        if (!is(name, v->name->text)) continue;
        if (v->output) error(name, "a named result has no prior value");
        if (is_constructor(s->instance->function) && (v == s->receiver || v->owner))
            error(name, "a constructor has no prior receiver value");
        if (s->virtual_self && v->immutable && (v->owner || is(name, "this"))) return v->ref;
        if (s->unevaluated) return reference(v->ref.slot, v->ref.type);
        if (s->proving) {
            int slot = slots(s, name, value_slots(v->ref.type));
            emit(s, name, PROOF_OLD, slot, v->ref.slot, 0, v->ref.type);
            return reference(slot, v->ref.type);
        }
        if (!v->entry.slot) {
            Instance *fn = s->instance;
            v->entry = reference(slots(s, name, value_slots(v->ref.type)), v->ref.type);
            Instruction *snapshot = allocate(sizeof(Instruction));
            *snapshot = (Instruction){.op = COPY, .token = name, .dst = v->entry.slot,
                                      .a = v->ref.slot, .imm = v->ref.type, .next = fn->first};
            fn->first = snapshot;
            if (!fn->last) fn->last = snapshot;
        }
        return v->entry;
    }
    error(name, "old requires a function parameter");
}
