#include "check.h"
#include "lean.h"
#include "proof.h"
#include "trial_layout.h"

static uint64_t sample(Type type, unsigned ordinal, unsigned column) {
    bool flag = unqualified(type) == BOOL;
    uint64_t lo = flag ? 0 : trial_order(type, -negative_limit(type));
    uint64_t hi = flag ? 1 : trial_order(type, maximum(type));
    uint64_t random = trial_mix(trial_mix(ordinal) + (column + 1) * UINT64_C(0x9e3779b97f4a7c15));
    unsigned edge = trial_edge(ordinal, column, false, random);
    return trial_order(type, trial_sample_integer(type, lo, hi, ordinal, column, false, edge, random));
}

static int literal_text(Check *s, Token *site, char *value) {
    int slot = slots(s, site, 1);
    emit(s, site, TEXT, slot, 0, 0, strlen(value))->text = value;
    return slot;
}

static void part(Check *s, Token *site, int slot, Type type) {
    fallible(s, emit(s, site, PRINT, 0, slot, 0, type), ERROR);
}

static void report(Check *s, Token *site, int prefix, int value, Type type, int end) {
    part(s, site, prefix, STR);
    if (type != VOID && type != NEVER) part(s, site, value, type);
    fallible(s, emit(s, site, PRINT, 0, end, 0, END_PRINT | STR), ERROR);
}

static void trial(Check *s, Instance *callee, const uint64_t *values, const int titles[5]) {
    Token *site = s->instance->function->name;
    int args = callee->arguments ? slots(s, site, callee->arguments) : 0;
    for (int j = 0; j < callee->arguments; ++j)
        emit(s, site, CONSTANT, args + j, 0, 0, values[j]);
    int result = slots(s, site, 1);
    Instruction *call = emit(s, site, INVOKE, result, args, 0, callee->result);
    call->callee = callee;
    call->target = label();
    call->handled = ABSENT_MASK | ERROR_MASK | PANIC_MASK;
    Label *none = label(), *err = label(), *panic = label(), *done = label();
    bind_label(s, call->target);
    jump(s, site, IF_TAG, NONE, none);
    jump(s, site, IF_TAG, ERROR, err);
    jump(s, site, IF_TAG, PANIC, panic);
    report(s, site, titles[0], result, callee->result, titles[4]);
    jump(s, site, JUMP, 0, done);
    bind_label(s, none);
    emit(s, site, CATCH, 0, 0, 0, 0);
    report(s, site, titles[1], 0, VOID, titles[4]);
    jump(s, site, JUMP, 0, done);
    for (unsigned j = 2; j < 4; ++j) {
        bind_label(s, j == 2 ? err : panic);
        int message = slots(s, site, 1);
        emit(s, site, CATCH, message, 0, 0, 0);
        report(s, site, titles[j], message, STR, titles[4]);
        emit(s, site, DROP, message, 0, 0, 0);
        if (j == 2) jump(s, site, JUMP, 0, done);
    }
    bind_label(s, done);
}

static void scalar_target(Instance *i) {
    Function *f = i->function;
    if (i->arguments != f->count || i->receiver_result || f->receiver || f->transaction || f->test)
        error(f->name, "Lean conformance needs a scalar function");
    if (i->result != VOID && i->result != NEVER && !integer(i->result) && unqualified(i->result) != BOOL)
        error(f->name, "Lean conformance needs an integer, boolean or void result");
    for (int j = 0; j < i->arguments; ++j)
        if (!integer(i->args[j]) && unqualified(i->args[j]) != BOOL)
            error(f->params[j].name, "Lean conformance generates integer and boolean inputs");
    for (Node *n = f->contracts; n; n = n->next)
        if (n->mode && is(n->token, "requires"))
            error(n->token, "Lean conformance cannot assume a proof-only precondition for generated inputs");
}

void prepare_conformance(Program *program) {
    Conformance *c = program->conformance;
    for (Instance *i = first_proof(program); i; i = next_proof(program, i)) {
        if (!lean_matches(i->function, c->selector)) continue;
        if (c->target) fatal("Lean conformance needs one unambiguous instance of '%s'", c->selector);
        c->target = i;
    }
    Instance *target = c->target;
    if (!target) fatal("no concrete function instance for '%s'", c->selector);
    if (target->function->lemma && !program->proof_report)
        error(target->function->name, "a lemma has no native execution, use lean --vacuity to sample its premises");
    scalar_target(target);
    c->count = target->arguments ? 32 : 1;
    if (target->arguments == 1 && unqualified(target->args[0]) == BOOL) c->count = 2;
    c->inputs = allocate(c->count * (size_t)target->arguments * sizeof(uint64_t));
    for (unsigned n = 0; n < c->count; ++n) {
        uint64_t *values = c->inputs + n * (size_t)target->arguments;
        for (int j = 0; j < target->arguments; ++j) values[j] = sample(target->args[j], n, (unsigned)j);
    }
    target->used = true;
    if (program->proof_report) {
        target->reachable = true;
        return;
    }
    if (++program->instance_count > MAX_INSTANCES) fatal("Lean conformance instance limit exceeded");
    Token *site = allocate(sizeof(*site));
    *site = *target->function->name;
    site->text = "$conform";
    site->length = 8;
    Function *f = allocate(sizeof(*f));
    *f = (Function){.name = site, .implicit = true, .module = program->root, .start = site, .end = site};
    Instance *runner = c->runner = allocate(sizeof(*runner));
    *runner = (Instance){.function = f, .slots = 1, .result = VOID, .results = 1, .reachable = true,
                         .retained = true, .used = true, .next = program->instances};
    f->specializations = runner;
    if (program->main) program->main->reachable = false;
    program->main = program->instances = runner;
    Check s = {.program = program, .module = program->root, .instance = runner};
    int titles[] = {literal_text(&s, site, "ok "), literal_text(&s, site, "none"),
                    literal_text(&s, site, "err "), literal_text(&s, site, "panic "), literal_text(&s, site, "\n")};
    for (unsigned n = 0; n < c->count; ++n)
        trial(&s, target, c->inputs + n * (size_t)target->arguments, titles);
    for (unsigned j = 0; j < 5; ++j) emit(&s, site, DROP, titles[j], 0, 0, 0);
    emit(&s, site, FINISH, 0, 0, 0, VOID);
}
