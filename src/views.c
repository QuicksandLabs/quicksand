#include "check.h"
#include "context.h"

typedef struct InterfaceSlot {
    Dispatch table;
    Instance contract;
    size_t capacity;
    bool queued;
    struct InterfaceSlot *next, *pending;
} InterfaceSlot;

typedef struct InterfaceViews {
    Record *base;
    Record **receivers;
    size_t count, capacity;
    unsigned char *present;
    size_t bytes;
    InterfaceSlot *slots;
} InterfaceViews;

Type interface_view(TypeRule *rule) {
    if (!rule->views) {
        rule->views = allocate(sizeof(InterfaceViews));
        Record *base = new_record(NULL, rule->name);
        base->interface = rule;
        base->defined = base->dynamic = true;
        rule->views->base = base;
    }
    return view_type(rule->views->base);
}

static Function *member_slot(Record *base, TypeMember *m, Token *name) {
    if (m->slot) return m->slot;
    Function *signature = m->signature;
    if (signature->count == MAX_ARGS) error(name, "too many parameters for a dynamic method");
    Function *f = m->slot = allocate(sizeof(Function));
    *f = *signature;
    f->receiver = base;
    ++f->count;
    f->params = allocate((size_t)f->count * sizeof(Param));
    Token *self = allocate(sizeof(Token));
    *self = *signature->name;
    self->text = "this";
    self->length = 4;
    f->params[0] = (Param){.name = self, .type = base->view->type};
    if (signature->count)
        memcpy(f->params + 1, signature->params, (size_t)signature->count * sizeof(Param));
    if (base->interface->kind == CALLABLE) {
        for (int j = 1; j < f->count; ++j) {
            Token *arg = allocate(sizeof(Token));
            *arg = *f->params[j].name;
            arg->text = format("$%d", j);
            arg->length = (uint32_t)strlen(arg->text);
            arg->kind = NAME;
            f->params[j].name = arg;
        }
    }
    return f;
}

Function *interface_method(Record *base, Token *name) {
    if (base->interface->kind == CALLABLE) return NULL;
    for (TypeMember *m = base->interface->members; m; m = m->next)
        if (m->method && is(name, m->signature->name->text)) return member_slot(base, m, name);
    return NULL;
}

Function *callable_slot(Record *base) {
    TypeMember *m = base->interface->members;
    return member_slot(base, m, m->signature->name);
}

static bool same_signature(Function *a, Function *b) {
    if (a->count != b->count || a->result != b->result || a->result_access != b->result_access ||
        a->outcomes != b->outcomes || a->reason_mask != b->reason_mask ||
        !outcome_row_same(a->outcome_row, b->outcome_row))
        return false;
    for (int j = 0; j < a->count; ++j)
        if (a->params[j].type != b->params[j].type || a->params[j].text_access != b->params[j].text_access)
            return false;
    return true;
}

Type callable_view(Program *program, TypeRule *rule) {
    rule->program = program;
    Function *signature = rule->members->signature;
    for (TypeRule *at = program->callable_views; at; at = at->next_view)
        if (same_signature(at->members->signature, signature)) return interface_view(at);
    rule->next_view = program->callable_views;
    program->callable_views = rule;
    return interface_view(rule);
}

Type callable_instance(Token *site, TypeRule *rule, Type *types) {
    Function *pattern = rule->members->signature;
    TypeRule *concrete = allocate(sizeof(TypeRule));
    *concrete = *rule;
    concrete->open = false;
    concrete->views = NULL;
    concrete->next_view = NULL;
    concrete->matches = NULL;
    Function *f = allocate(sizeof(Function));
    *f = *pattern;
    f->params = allocate((size_t)(f->count ? f->count : 1) * sizeof(Param));
    for (int j = 0; j < f->count; ++j) {
        f->params[j] = pattern->params[j];
        f->params[j].type = types[j];
        if (open_type(types[j])) error(site, "unbound generic type");
    }
    f->result = types[f->count];
    const char *label = "fn(";
    for (int j = 0; j < f->count; ++j) label = format("%s%s%s", label, j ? ", " : "", type_string(types[j]));
    label = format("%s) -> %s%s%s%s", label, type_string(f->result), f->outcomes & NONE ? " none" : "",
                   f->outcomes & ERROR ? " err" : "", f->outcomes & PANIC ? " panic" : "");
    concrete->name = allocate(sizeof(Token));
    *concrete->name = *rule->name;
    concrete->name->text = (char *)label;
    concrete->name->length = (uint32_t)strlen(label);
    f->name = concrete->name;
    concrete->members = allocate(sizeof(TypeMember));
    *concrete->members = *rule->members;
    concrete->members->signature = f;
    concrete->members->slot = NULL;
    return callable_view(rule->program, concrete);
}

TypeRule *callable_view_rule(Type type) {
    if (type < 256) return NULL;
    Record *view = record(type);
    if (!view || !view->view_of || !view->view_of->interface) return NULL;
    TypeRule *rule = view->view_of->interface;
    return rule->kind == CALLABLE ? rule : NULL;
}

static void schedule(Program *p, InterfaceSlot *slot) {
    if (slot->queued) return;
    slot->queued = true;
    slot->pending = p->pending_slots;
    p->pending_slots = slot;
}

void add_receiver(Check *s, TypeRule *rule, Record *r, Token *site) {
    if (r->capability || r->view_of || r->tuple || r->tag_type || vector_type(r->type))
        error(site, "only a concrete object can supply an interface view");
    for (int j = 0; r->callable && j < r->count; ++j)
        if (owned_state(r, j))
            unsupported(site, "a function type for a move closure that changes what it captured, call it by name");
    require_type(s, rule, r->type, site);
    InterfaceViews *views = rule->views;
    unsigned id = r->type >> 8;
    if (id / 8 >= views->bytes) {
        size_t n = views->bytes ? views->bytes : 8;
        while (id / 8 >= n) n *= 2;
        unsigned char *present = allocate(n);
        if (views->bytes) memcpy(present, views->present, views->bytes);
        views->present = present;
        views->bytes = n;
    }
    unsigned bit = 1u << (id % 8);
    if (views->present[id / 8] & bit) return;
    views->present[id / 8] |= bit;
    if (views->count == views->capacity) {
        size_t before = views->count * sizeof(Record *);
        views->capacity = views->capacity ? views->capacity * 2 : 4;
        views->receivers = resize_array(views->receivers, before, before, views->capacity * sizeof(Record *));
    }
    views->receivers[views->count++] = r;
    for (InterfaceSlot *slot = views->slots; slot; slot = slot->next) schedule(s->program, slot);
}

uint64_t view_arguments(const Function *method, const Type *types) {
    uint64_t mask = 0;
    for (int j = 0; j < method->count; ++j)
        if (text_view_type(types[j]) && !text_view_type(method->params[j].type)) mask |= UINT64_C(1) << j;
    return mask;
}

Instance *interface_call(Check *s, Record *base, Function *method, Type *types, Dispatch **table) {
    InterfaceViews *views = base->interface->views;
    uint64_t text_views = view_arguments(method, types);
    for (InterfaceSlot *at = views->slots; at; at = at->next) {
        Dispatch *d = &at->table;
        if (d->contract != method || d->context != s->context || d->profile != s->profile ||
            d->text_views != text_views) continue;
        *table = d;
        return &at->contract;
    }
    InterfaceSlot *slot = allocate(sizeof(InterfaceSlot));
    slot->next = views->slots;
    views->slots = slot;
    Dispatch *d = &slot->table;
    d->contract = method;
    d->base = base;
    d->context = s->context;
    d->profile = s->profile;
    d->text_views = text_views;
    d->index = base->method_count++;
    d->next = s->program->dispatches;
    s->program->dispatches = d;
    Instance *contract = &slot->contract;
    contract->function = method;
    contract->args = types;
    contract->result = method->result;
    contract->results = value_slots(method->result);
    for (int j = 0; j < method->count; ++j) contract->arguments += value_slots(types[j]);
    if (views->count) schedule(s->program, slot);
    *table = d;
    return contract;
}

static Node *syntax_node(Kind kind, Token *token) {
    Node *n = allocate(sizeof(Node));
    n->kind = kind;
    n->token = token;
    return n;
}

typedef struct CallableEntry {
    Function *slot, *entry;
    struct CallableEntry *next;
} CallableEntry;

static Function *callable_entry(Record *r, Function *slot) {
    for (CallableEntry *at = r->entries; at; at = at->next)
        if (at->slot == slot) return at->entry;
    Function *callable = r->callable;
    Function *f = allocate(sizeof(Function));
    CallableEntry *cached = allocate(sizeof(CallableEntry));
    *cached = (CallableEntry){slot, f, r->entries};
    r->entries = cached;
    f->module = callable->module;
    f->name = allocate(sizeof(Token));
    *f->name = *slot->name;
    unsigned ordinal = 1;
    for (Function *at = callable->module->lambdas; callable->owner && at && at != callable; at = at->next) ++ordinal;
    f->name->text = callable->owner ? format("lambda #%u", ordinal) : format("fn %s", callable->name->text);
    f->name->length = (uint32_t)strlen(f->name->text);
    f->start = callable->start;
    f->end = callable->end;
    f->receiver = r;
    f->count = slot->count;
    f->params = allocate((size_t)f->count * sizeof(Param));
    memcpy(f->params, slot->params, (size_t)f->count * sizeof(Param));
    f->params[0].type = r->type;
    if (callable_view_rule(slot->result)) f->result = slot->result;
    Node *call = syntax_node(CALL, slot->name);
    call->a = syntax_node(IDENT, f->params[0].name);
    Node **tail = &call->b;
    for (int j = 1; j < f->count; ++j) {
        Node *arg = syntax_node(ARGUMENT, f->params[j].name);
        arg->a = syntax_node(IDENT, f->params[j].name);
        *tail = arg;
        tail = &arg->next;
    }
    Node *body = f->body = syntax_node(BLOCK, slot->name);
    if (slot->result == VOID) {
        body->a = syntax_node(EVAL, slot->name);
        body->a->a = call;
    } else {
        body->a = syntax_node(RETURN, slot->name);
        body->a->a = call;
    }
    return f;
}

void complete_dispatch(Program *p) {
    while (p->pending_slots) {
        InterfaceSlot *slot = p->pending_slots;
        p->pending_slots = slot->pending;
        Dispatch *d = &slot->table;
        TypeRule *rule = d->base->interface;
        InterfaceViews *views = rule->views;
        while (d->count < views->count) {
            Record *receiver = views->receivers[d->count];
            Function *method = rule->kind == CALLABLE ? callable_entry(receiver, d->contract) :
                               find_method(receiver, d->contract->name);
            if (!method) error(receiver->name, "missing dynamic method '%s'", d->contract->name->text);
            if (operator_function(method) || updates_receiver(method))
                error(method->name, "an operator or mutating member cannot occupy a read-only dynamic slot");
            if (private_name(method->name)) error(method->name, "a private method cannot occupy a public dynamic slot");
            if (method->targets) error(method->name, "a dynamic method cannot also select a target at startup");
            if (d->count == slot->capacity) {
                size_t before = d->count * sizeof(Instance *);
                slot->capacity = views->capacity;
                d->targets = resize_array(d->targets, before, before, slot->capacity * sizeof(Instance *));
            }
            Type *args = slot->contract.args;
            if (generic_record(method->receiver)) {
                size_t bytes = (size_t)method->count * sizeof(Type);
                args = allocate(bytes);
                memcpy(args, slot->contract.args, bytes);
                args[0] = view_type(receiver);
            }
            Instance *target = specialize_profile(p, method, args, 0, d->context, d->profile);
            if (rule->kind != CALLABLE) check_interface_method(p, rule, method->name, d->contract, target);
            d->targets[d->count++] = target;
        }
        d->receivers = views->receivers;
        slot->queued = false;
    }
}
