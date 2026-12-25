#include "check.h"
#include "quartz.h"
#include "usage.h"

static unsigned lemma_budget(Program *p, Function *f) {
    unsigned requested = (unsigned)f->body->mode;
    if (!requested) return p->written_budget;
    return p->written_budget == DEFAULT_WRITTEN_BUDGET || requested < p->written_budget ? requested : p->written_budget;
}

static void premise(Check *s, Node *clause, Label *end) {
    Ref condition = predicate(s, clause->a);
    jump(s, clause->token, IF_FALSE, condition.slot, end);
}

static Function *lookup_lemma(Check *s, Node *method) {
    if (!method->name) {
        Function *f = resolve_lemma(s->module, method->token);
        if (f) return f;
    }
    Token *key = method->name ? method->name : method->token;
    for (Import *item = s->module->imports; item; item = item->next) {
        if (!item->module || item->qualified != (method->name != NULL) || !is(item->alias, key->text)) continue;
        Function *f = public_lemma(item->module, method->token);
        if (f) use_import(s, item);
        return f;
    }
    return NULL;
}

static void invoke(Check *s, Node *method, QuartzClause *q, int result, Label *end) {
    Function *f = lookup_lemma(s, method);
    if (!f) error(method->token, "unknown lemma '%s'", method->token->text);
    q->dependency = f;
    Check scope = {.program = s->program, .module = f->module, .instance = s->instance, .usage = s->usage,
                   .contract = P_ASSERT, .proving = true};
    int index = 0;
    Ref args[LINEAR_VARIABLES] = {0};
    for (Node *arg = method->b; arg; arg = arg->next) {
        if (arg->a->kind == SPREAD) error(arg->token, "cannot spread arguments into a lemma");
        if (arg->name) {
            index = 0;
            while (index < f->count && !is(arg->name, f->params[index].name->text)) ++index;
            if (index == f->count) error(arg->name, "unknown lemma parameter '%s'", arg->name->text);
        }
        if (index >= f->count) error(arg->token, "too many lemma arguments");
        if (args[index].type) error(arg->token, "duplicate lemma argument");
        Type type = f->params[index].type;
        Ref actual = value(s, arg->a, type);
        if (actual.type != type)
            error(arg->token, "lemma parameter '%s' expects %s, got %s", f->params[index].name->text,
                  type_string(type), type_string(actual.type));
        args[index++] = actual;
    }
    for (int j = 0; j < f->count; ++j) {
        Param param = f->params[j];
        if (!args[j].type) error(method->token, "missing lemma argument '%s'", param.name->text);
        declare_argument(&scope, param.name, args[j]);
    }
    scope.proof_remaining = s->proof_remaining;
    Node *n = f->contracts;
    if (is(n->token, "requires")) {
        emit(s, method->token, CONSTANT, result, 0, 0, 0);
        for (; n && is(n->token, "requires"); n = n->next) premise(&scope, n, end);
        emit(s, method->token, CONSTANT, result, 0, 0, 1);
    }
    for (; n; n = n->next) premise(&scope, n, end);
    s->proof_remaining = scope.proof_remaining;
}

static Obligation *goal(Check context, Node *clause, QuartzClause *q, Node *method) {
    Instance *owner = context.instance;
    Function *f = owner->function;
    Instance body = {.function = f, .args = owner->args, .arguments = owner->arguments, .slots = owner->slots,
                     .profile = owner->profile, .context = owner->context};
    context.instance = &body;
    context.handler = NULL;
    context.handled = 0;
    context.typed_handled = (OutcomeRow){0};
    context.proving = true;
    if (f->lemma) {
        for (int j = 0; j < f->count; ++j) {
            Param param = f->params[j];
            Variable *v = declare_argument(&context, param.name, reference(j + 1, param.type));
            v->parameter = true;
        }
    }
    int result = slots(&context, clause->token, 1);
    emit(&context, clause->token, CONSTANT, result, 0, 0, 1);
    Label *done = label();
    if (!method) q->premise_end = done;
    if (f->lemma) {
        for (Node *n = f->contracts; n && is(n->token, "requires"); n = n->next)
            premise(&context, n, done);
        if (method)
            for (Node *n = f->body->a; n && n != clause; n = n->next) premise(&context, n, done);
    }
    if (method && method->kind == CALL) invoke(&context, method, q, result, done);
    Ref conclusion = predicate(&context, clause->a);
    emit(&context, clause->token, COPY, result, conclusion.slot, 0, BOOL);
    bind_label(&context, done);
    Obligation *g = allocate(sizeof(*g));
    *g = (Obligation){.clause = clause, .site = clause->token, .first = body.first, .quartz = q,
                      .base = owner->slots, .limit = body.slots, .result = result, .budget = context.proof_remaining,
                      .reason = clause->kind == ASSERT ? P_ASSERT : P_POST};
    return g;
}

void quartz_use(Check *s, Obligation *g) {
    Check context = *s;
    context.proof_remaining = g->budget;
    g->quartz->derivation = goal(context, g->clause, g->quartz, g->clause->b);
}

static Obligation **lemma_goal(Program *p, Instance *owner, Node *clause, Node *method,
                               unsigned *remaining, Obligation **tail) {
    Function *f = owner->function;
    Check context = {.program = p, .module = f->module, .instance = owner, .usage = owner,
                     .contract = P_ASSERT, .proof_remaining = *remaining};
    QuartzClause *q = allocate(sizeof(*q));
    q->method = method->token;
    q->remaining = remaining;
    *tail = goal(context, clause, q, NULL);
    *remaining = (*tail)->budget;
    Node *facts = f->body->a;
    if ((facts && facts != clause) || method->kind == CALL) {
        context.proof_remaining = *remaining;
        q->derivation = goal(context, clause, q, method);
        *remaining = q->derivation->budget;
    }
    return &(*tail)->next;
}

static Digest key(Function *f) {
    Hash hash = hash_start();
    hash_string(&hash, "quartz/lemma/1");
    for (Token *t = f->start; t < f->end; ++t) {
        hash_bytes(&hash, &t->kind, sizeof(t->kind));
        hash_field(&hash, t->text, t->length);
    }
    for (int j = 0; j < f->count; ++j) hash_bytes(&hash, &f->params[j].type, sizeof(Type));
    return hash_end(&hash);
}

static void visit(Instance *i, unsigned char *state, Instance **ordered, unsigned *size, unsigned depth) {
    if (state[i->ordinal] == 2) return;
    if (depth == MAX_DEPTH) error(i->function->name, "lemma dependency depth exceeded");
    state[i->ordinal] = 1;
    for (Obligation *g = i->proofs; g; g = g->next) {
        QuartzClause *q = g->quartz;
        if (!q->dependency) continue;
        Instance *child = q->dependency->specializations;
        if (state[child->ordinal] == 1)
            error(q->method, "cyclic lemma dependency requires a decreasing measure");
        visit(child, state, ordered, size, depth + 1);
    }
    state[i->ordinal] = 2;
    ordered[(*size)++] = i;
}

void prepare_lemmas(Program *p) {
    unsigned count = 0;
    for (Module *m = p->modules; m; m = m->next) {
        for (Function *f = m->lemmas; f; f = f->next) {
            if (++count > MAX_INSTANCES) error(f->name, "too many lemmas");
            if (resolve(m, f->name) || find_record(m, f->name) || type_name(f->name->text) || is(f->name, "main"))
                error(f->name, "lemma name '%s' conflicts with a declaration", f->name->text);
            Instance *i = allocate(sizeof(*i));
            *i = (Instance){.function = f, .slots = f->count + 1, .arguments = f->count, .result = VOID,
                            .next = p->lemmas, .ordinal = count - 1, .key = key(f)};
            p->lemmas = i;
            f->specializations = i;
            if (f->count) i->args = allocate((size_t)f->count * sizeof(Type));
            for (int j = 0; j < f->count; ++j) i->args[j] = f->params[j].type;
            Obligation **tail = &i->proofs;
            unsigned *remaining = allocate(sizeof(*remaining));
            *remaining = lemma_budget(p, f);
            for (Node *n = f->body->a; n; n = n->next) tail = lemma_goal(p, i, n, n->b, remaining, tail);
            for (Node *n = f->contracts; n; n = n->next)
                if (is(n->token, "ensures")) tail = lemma_goal(p, i, n, f->body->b, remaining, tail);
            i->first = i->last = allocate(sizeof(Instruction));
            *i->first = (Instruction){.op = FINISH, .token = f->name, .imm = VOID};
        }
    }
    if (!count) return;
    Instance **ordered = allocate(count * sizeof(*ordered));
    unsigned char *state = allocate(count);
    unsigned size = 0;
    for (Instance *i = p->lemmas; i; i = i->next) visit(i, state, ordered, &size, 0);
    p->lemmas = ordered[0];
    for (unsigned j = 0; j < size; ++j) ordered[j]->next = j + 1 < size ? ordered[j + 1] : NULL;
}
