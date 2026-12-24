#include "check.h"
#include "context.h"

bool unnamed_tuple_target(Record *from, Record *to) {
    if (!from->tuple || !to->tuple || !from->count || from->count != to->count ||
        !from->fields[0].name || to->fields[0].name) return false;
    for (int j = 0; j < from->count; ++j)
        if (from->fields[j].type != to->fields[j].type) return false;
    return true;
}

void protect_field(ResultUse *use, int field, Ref target) {
    use->existing |= UINT64_C(1) << field;
    if (use->targets) use->targets[field] = target.slot;
}

ResultUse *protect_results(Check *s, Instruction *before, Ref value, Ref target) {
    Record *r = record(value.type);
    if (!r || !r->tuple) return NULL;
    Instruction *call = before ? before->next : s->instance->first;
    while (call && (call->op != INVOKE || call->dst != value.slot)) call = call->next;
    if (!call) return NULL;
    ResultUse *use = allocate(sizeof(ResultUse));
    use->call = call;
    use->next = s->instance->result_uses;
    s->instance->result_uses = use;
    if (call == s->tuple_call) {
        use->inputs = s->tuple_inputs;
        use->targets = allocate((size_t)r->count * sizeof(*use->targets));
    }
    if (target.type)
        for (int j = 0; j < r->count; ++j) protect_field(use, j, field_ref(target, r->fields[j]));
    return use;
}

static Ref results(Check *s) {
    return reference(s->instance->arguments + 1, s->instance->result);
}

static Token *result_name(Function *f, Record *r, int j) {
    return f->result_names ? f->result_names[j] : r->fields[j].name;
}

void bind_results(Check *s, Record *r) {
    Function *f = s->instance->function;
    Ref tuple = results(s);
    for (int j = 0; j < r->count; ++j) {
        Token *name = result_name(f, r, j);
        if (is(name, "result")) error(name, "reserved result name");
        if (s->receiver) {
            Variable **link = &s->vars;
            while (*link && !is(name, (*link)->name->text)) link = &(*link)->next;
            if (*link && (*link)->owner == s->receiver) *link = (*link)->next;
        }
        Variable *v = declare(s, name, field_ref(tuple, r->fields[j]), false);
        v->parameter = v->output = true;
        if (string(v->ref.type)) v->ref.access = TEXT_GROW;
    }
    s->parameters = s->vars;
}

void finish_results(Check *s, Token *site, Ref result) {
    if (!result.type) {
        result = results(s);
        Record *r = record(result.type);
        for (int j = 0; j < r->count; ++j) {
            Token *name = result_name(s->instance->function, r, j);
            Variable *field = lookup(s, name, false);
            if (field && field->ref.text_local_borrow)
                error(site, "a string view cannot escape its local owner; return copy(view) or borrow from a caller parameter");
            emit(s, name, READ_BINDING, 0, result.slot + r->fields[j].offset, 0, 0);
        }
        if (r->borrows) {
            check_borrowed(s, site, result);
            pointer_return(s, site, result);
        }
    }
    if (s->guards) check_escape(s, site, result.type, result.slot);
    check_postconditions(s, result);
    emit(s, site, FINISH, 0, result.slot, 0, result.type);
}
