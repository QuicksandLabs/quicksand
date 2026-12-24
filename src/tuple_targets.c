#include "check.h"

typedef struct {
    Ref base, dest;
    Variable *root;
} TupleField;

typedef struct TuplePlan {
    Node *pattern, *source;
    TupleField *fields;
    RowEdit *edits;
    int count;
    bool indexed;
} TuplePlan;

static TuplePlan tuple_plan(Node *pattern, int mode) {
    TuplePlan plan = {.pattern = pattern};
    for (Node *item = pattern->a; item; item = item->next) {
        if (!mode && !item->name && (item->a->kind == FIELD || item->a->kind == INDEX)) plan.indexed = true;
        else if (item->name || item->a->kind != IDENT) error(item->token, "expected a name or '_' in tuple pattern");
        else if (!is(item->token, "_")) {
            for (Node *p = pattern->a; p != item; p = p->next) {
                if (p->a->kind == IDENT && is(item->token, p->token->text))
                    error(item->token, "overlapping tuple assignment");
            }
        }
        ++plan.count;
    }
    return plan;
}

static void addresses(Check *s, TuplePlan *plan) {
    if (!plan->indexed || plan->fields) return;
    plan->fields = allocate((size_t)plan->count * sizeof(*plan->fields));
    TupleField *field = plan->fields;
    for (Node *item = plan->pattern->a; item; item = item->next, ++field) {
        Node *place = item->a;
        if (place->kind == INDEX) field->dest = edit_index(s, place, &plan->edits);
        if (place->kind != FIELD) continue;
        field->base = edit_row(s, place, &plan->edits, &field->root);
        if (!field->base.type) field->base = assignment_base(s, place->a, &field->root);
        field->dest = field_value(s, field->base, place->name);
    }
}

void tuple_addresses(Check *s, Node *call, Variable *vars, Module *module, TypeBindings bindings) {
    if (s->tuple_targets->source != call) return;
    Check caller = *s;
    caller.vars = vars;
    caller.module = module;
    caller.bindings = bindings;
    caller.tuple_targets = NULL;
    addresses(&caller, s->tuple_targets);
}

static void tuple_target(Token *site, TupleRange *targets, int index, Ref dest, bool borrowed) {
    int end = dest.slot + (borrowed ? 1 : value_slots(dest.type));
    for (int j = 0; j < index; ++j) {
        TupleRange other = targets[j];
        if (other.first < end && dest.slot < other.past) error(site, "overlapping tuple assignment");
    }
    targets[index] = (TupleRange){dest.slot, end};
}

static void protect_target(ResultUse *use, int field, Ref dest, int origin) {
    if (origin) {
        dest.slot = origin;
        use->indexed |= UINT64_C(1) << field;
    }
    protect_field(use, field, dest);
}

static void unpack_to(Check *s, TuplePlan *plan, Ref input, int mode, ResultUse *use) {
    Node *pattern = plan->pattern;
    Record *r = record(input.type);
    if (!r || !r->tuple) error(pattern->token, "destructuring requires a tuple");
    if (plan->count != r->count) error(pattern->token, "tuple pattern needs %d elements", r->count);
    TupleRange *targets = plan->indexed ? allocate((size_t)plan->count * sizeof(*targets)) : NULL;
    Variable **roots = plan->indexed && (s->program->has_invariants || s->instance->pointers) ?
                       allocate((size_t)plan->count * sizeof(*roots)) : NULL;
    Ref source = snapshot(s, pattern->token, input, false);
    addresses(s, plan);
    int j = 0;
    for (Node *item = pattern->a; item; item = item->next, ++j) {
        Token *name = item->token;
        if (item->a->kind == IDENT && is(name, "_")) continue;
        Field field = r->fields[j];
        Ref value_ref = field_ref(source, field);
        if (pointer_type(value_ref.type)) value_ref = pointer_value(s, value_ref);
        if (item->a->kind != IDENT) {
            TupleField target = plan->fields[j];
            Ref dest = target.dest;
            if (roots) roots[j] = target.root;
            tuple_target(name, targets, j, dest, false);
            if (use) protect_target(use, j, dest, row_origin(plan->edits, dest.slot));
            if (item->a->kind == INDEX) exact_row(name, dest.type, value_ref.type);
            value_ref = convert(s, name, value_ref, dest.type, false);
            if (dest.shape) value_ref = fixed_copy(s, name, value_ref, dest.shape);
            if (target.root) store_field(s, name, target.root, target.base, dest, value_ref);
            else {
                Instruction *stage = emit(s, name, COPY, dest.slot, value_ref.slot, 0, dest.type);
                if (item->a->kind == INDEX && owned_type(dest.type)) stage->tuple_stage = true;
            }
            continue;
        }
        Variable *var = lookup(s, name, false);
        if (!var) {
            if (!mode && s->instance->function->explicit_locals)
                error(name, "implicit declaration of '%s', use let or mut", name->text);
            int dst = slots(s, name, value_slots(value_ref.type));
            var = declare(s, name, reference(dst, value_ref.type), mode == 1 || mode == 3);
            var->explicit_mut = mode == 2;
        } else {
            if (mode) error(name, "cannot redeclare '%s'", name->text);
            if (use && !var->output) protect_target(use, j, var->ref, var->path ? var->path->base : var->collection);
            writable(s, var, name, true);
            if (!var->column && row_record(var->collection_type)) exact_row(name, var->ref.type, value_ref.type);
            value_ref = convert(s, name, value_ref, var->ref.type, false);
            if (var->ref.shape) value_ref = fixed_copy(s, name, value_ref, var->ref.shape);
        }
        if (targets) tuple_target(name, targets, j, var->ref, var->collection != 0);
        store_value(s, var, name, NULL, value_ref);
    }
    if (plan->edits) commit_rows(s, pattern->token, plan->edits, targets, plan->count);
    if (roots && s->instance->pointers) {
        for (int k = 0; k < plan->count; ++k)
            if (roots[k] && borrowed_record(roots[k]->ref.type))
                check_borrowed(s, pattern->token, roots[k]->ref);
    }
    if (roots && s->program->has_invariants) check_tuple_mutation(s, pattern, roots);
}

void assign_tuple(Check *s, Node *n) {
    TuplePlan plan = tuple_plan(n->a, n->mode);
    plan.source = n->b;
    TuplePlan *previous = s->tuple_targets;
    s->tuple_targets = plan.indexed ? &plan : NULL;
    Instruction *before = s->instance->last;
    Ref input = value(s, n->b, UNKNOWN);
    s->tuple_targets = previous;
    ResultUse *use = n->mode ? NULL : protect_results(s, before, input, (Ref){0});
    unpack_to(s, &plan, input, n->mode, use);
}

void unpack(Check *s, Node *pattern, Ref input, int mode) {
    TuplePlan plan = tuple_plan(pattern, mode);
    unpack_to(s, &plan, input, mode, NULL);
}
