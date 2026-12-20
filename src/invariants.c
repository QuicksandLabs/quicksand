#include "check.h"

void check_object(Check *s, Token *site, Ref object, const Ref *values) {
    Record *r = record(object.type);
    if (!r || !r->constrained) return;
    Record *lineage[MAX_DEPTH + 1];
    int count = 0;
    for (Record *at = r; at; at = at->base) {
        if (!at->invariants) continue;
        if (count > MAX_DEPTH) error(site, "invariant inheritance chain too deep");
        lineage[count++] = at;
    }
    while (count) {
        Record *owner = lineage[--count];
        owner->invariants_checked = true;
        Check scope = *s;
        scope.module = owner->module;
        scope.bindings = owner->application ? (TypeBindings){model_scheme(owner), owner->application->arguments} :
                                             (TypeBindings){0};
        scope.chain = NULL;
        scope.growing = scope.temporary = NULL;
        scope.receiver = NULL;
        scope.virtual_self = 0;
        Ref base = reference(object.slot, owner->type | (object.type & TAINT));
        Variable self = {.name = owner->self, .ref = base, .immutable = true, .parameter = true};
        scope.vars = &self;
        bind_receiver_fields(&scope, owner, &self, values);
        scope.parameters = scope.vars;
        for (Node *clause = owner->invariants; clause; clause = clause->next)
            check_invariant(&scope, clause, site, values != NULL);
    }
}

void validate_invariants(Program *program) {
    Program scratch = *program;
    scratch.querying = scratch.recording = false;
    unsigned count;
    Record *const *types = record_types(&count);
    for (unsigned j = 0; j < count; ++j) {
        Record *r = types[j];
        if (!r->invariants || r->invariants_checked || generic_record(r)) continue;
        Function f = {.module = r->module, .name = r->name, .receiver = r};
        Instance i = {.function = &f, .slots = 1 + value_slots(r->type)};
        Check s = {.program = &scratch, .instance = &i, .usage = &i, .module = r->module};
        check_object(&s, r->name, reference(1, r->type), NULL);
    }
}

typedef struct Change {
    Ref object;
    struct Change *next;
} Change;

static void remember(Change **changes, Ref object) {
    Record *r = record(object.type);
    if (!r || !r->constrained) return;
    for (Change *c = *changes; c; c = c->next)
        if (c->object.slot == object.slot && c->object.type == object.type) return;
    Change *change = allocate(sizeof(Change));
    *change = (Change){object, *changes};
    *changes = change;
}

static void changed_path(Check *s, Token *site, Variable *root, Node *target, Change **changes) {
    Token *path[MAX_DEPTH];
    int count = 0;
    Node *parent = target->kind == FIELD ? target->a : target;
    while (parent->kind == FIELD) {
        if (count == MAX_DEPTH) error(site, "assignment path too deep");
        path[count++] = parent->name;
        parent = parent->a;
    }
    Ref current = root->ref;
    if (root != s->receiver) remember(changes, current);
    while (count) {
        current = field_value(s, current, path[--count]);
        remember(changes, current);
    }
}

void check_mutation(Check *s, Token *site, Variable *root, Node *target) {
    Change *changes = NULL;
    changed_path(s, site, root, target, &changes);
    for (Change *c = changes; c; c = c->next) check_object(s, site, c->object, NULL);
}

void check_tuple_mutation(Check *s, Node *pattern, Variable **roots) {
    Change *changes = NULL;
    for (Node *item = pattern->a; item; item = item->next, ++roots)
        if (*roots) changed_path(s, item->token, *roots, item->a, &changes);
    for (Change *c = changes; c; c = c->next) check_object(s, pattern->token, c->object, NULL);
}
