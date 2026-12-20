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

Function *interface_method(Record *base, Token *name) {
    for (TypeMember *m = base->interface->members; m; m = m->next) {
        Function *signature = m->signature;
        if (!m->method || !is(name, signature->name->text)) continue;
        if (m->slot) return m->slot;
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
        return f;
    }
    return NULL;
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

Instance *interface_call(Check *s, Record *base, Function *method, Type *types, Dispatch **table) {
    InterfaceViews *views = base->interface->views;
    for (InterfaceSlot *at = views->slots; at; at = at->next) {
        Dispatch *d = &at->table;
        if (d->contract != method || d->context != s->context || d->profile != s->profile) continue;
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

void complete_dispatch(Program *p) {
    while (p->pending_slots) {
        InterfaceSlot *slot = p->pending_slots;
        p->pending_slots = slot->pending;
        Dispatch *d = &slot->table;
        TypeRule *rule = d->base->interface;
        InterfaceViews *views = rule->views;
        while (d->count < views->count) {
            Record *receiver = views->receivers[d->count];
            Function *method = find_method(receiver, d->contract->name);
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
            check_interface_method(p, rule, method->name, d->contract, target);
            d->targets[d->count++] = target;
        }
        d->receivers = views->receivers;
        slot->queued = false;
    }
}
