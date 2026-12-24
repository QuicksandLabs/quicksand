#include "check.h"
#include "context.h"

bool linear(Type type) {
    return record(type) && record(type)->destroyers;
}

static bool destroyer(Record *r, Function *f) {
    for (Destroyer *d = r->destroyers; d; d = d->next)
        if (d->function == f) return true;
    return false;
}

void resolve_destroyers(Program *program) {
    for (Module *m = program->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            for (Destroyer *d = r->destroyers; d; d = d->next) {
                for (Function *f = m->functions; f; f = f->next) {
                    if (!f->receiver && !f->test && is(d->name, f->name->text)) d->function = f;
                }
                Function *f = d->function;
                if (!f || !f->count || f->params[0].type != r->type || f->params[0].copy)
                    error(d->name, "destroyer '%s' must take %s by value first", d->name->text, r->name->text);
                if (d->failure) {
                    if (f->count != 1) error(d->name, "failure destroyer must take exactly one parameter");
                    r->failure = f;
                }
            }
        }
        for (Function *f = m->functions; f; f = f->next) {
            for (int j = 0; j < f->count; ++j) {
                Param p = f->params[j];
                if (!linear(p.type)) continue;
                if (p.copy) error(p.name, "cannot copy a linear value");
                if (p.value) error(p.name, "a linear parameter cannot have a default");
                if (f->recursion) unsupported(p.name, "recursion limits on linear transfers");
            }
        }
    }
}

void link_cleanup(Program *program) {
    for (Instance *i = program->instances; i; i = i->next) {
        i->needs_cleanup = false;
        for (Resource *r = i->resources; r; r = r->next) {
            if (!r->record->task) i->needs_cleanup = true;
            if (!r->record->failure || r->destroyer_input) continue;
            if (!r->cleanup) r->cleanup = r->record->failure->specializations;
            if (!r->cleanup) error(r->name, "missing concrete failure destroyer");
            if (linear(r->cleanup->result)) error(r->name, "a failure destroyer cannot return a linear value");
            if (typed_outcome_return(r->cleanup))
                unsupported(r->cleanup->function->name, "a typed panic out of a failure destroyer");
        }
    }
}

static Resource *resource(Check *s, int slot) {
    for (Resource *r = s->instance->resources; r; r = r->next)
        if (r->slot == slot) return r;
    return NULL;
}

void acquire_resource(Check *s, Token *t, Ref v, bool parameter) {
    if (!linear(v.type) || s->unevaluated) return;
    if (s->context && metered(s) && !record(v.type)->task)
        error(t, "linear acquisition under a work budget needs reserved cleanup credit");
    if (pure_clause(s)) error(t, "a contract cannot acquire a linear value");
    Resource *r = resource(s, v.slot);
    if (!r) {
        r = allocate(sizeof(Resource));
        r->name = t;
        r->record = record(v.type);
        r->slot = v.slot;
        r->flag = slots(s, t, 1);
        r->destroyer_input = parameter && destroyer(r->record, s->instance->function);
        if (r->record->worker) typed_thread(s, r->record->worker);
        if ((s->program->contexts || s->program->cpu_regions) && r->record->failure && !r->destroyer_input) {
            Function *f = r->record->failure;
            if (context_function(s, f) != f) unsupported(t, "mocking a linear failure destroyer");
            r->cleanup = specialize_profile(s->program, f, &v.type, s->call_depth + 1, s->context, s->profile);
            remember_call(s, f, r->cleanup);
        }
        r->next = s->instance->resources;
        s->instance->resources = r;
    }
    emit(s, t, WRITE_BINDING, v.slot, 0, 0, 0);
    Instruction *op = emit(s, t, ACQUIRE, r->flag, v.slot, 0, v.type);
    op->resource = r;
    op->seen_outcomes = r->record->worker && typed_outcome_return(r->record->worker);
}

void move_resource(Check *s, Token *t, Ref v) {
    if (!linear(v.type) || s->unevaluated) return;
    if (pure_clause(s)) error(t, "a contract cannot consume a linear value");
    Resource *r = resource(s, v.slot);
    if (!r) error(t, "cannot move a borrowed linear value");
    emit(s, t, READ_BINDING, 0, v.slot, 0, 0);
    emit(s, t, MOVE_BINDING, v.slot, 0, 0, 0);
    emit(s, t, CONSUME, r->flag, 0, 0, v.type)->resource = r;
}

Ref destruct(Check *s, Node *n) {
    Token *t = n->name;
    Variable *v = lookup(s, t, true);
    Record *r = record(v->ref.type);
    if (!r || !r->destroyers || !destroyer(r, s->instance->function))
        error(t, "destruct is only allowed in a listed destroyer of this type");
    move_resource(s, t, v->ref);
    if (!r->count) return reference(0, VOID);
    if (r->count == 1) return snapshot(s, t, field_ref(v->ref, r->fields[0]), false);
    Field *fields = allocate((size_t)r->count * sizeof(Field));
    for (int j = 0; j < r->count; ++j) fields[j].type = r->fields[j].type;
    Ref tuple = reference(v->ref.slot, tuple_type(t, fields, r->count));
    return snapshot(s, t, tuple, false);
}
