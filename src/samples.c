#include "samples.h"
#include "query_trace.h"

typedef struct {
    Ref data[SAMPLE_FIELDS];
    unsigned count;
    Projection *projection;
} Components;

bool track_call(Check *s, Node *n) {
    if (!is(n->name, "track") || n->a->kind != IDENT || !is(n->a->token, "sim")) return false;
    for (Variable *v = s->vars; v; v = v->next)
        if (is(v->name, "sim")) return false;
    for (Import *i = s->module->imports; i; i = i->next)
        if (is(i->alias, "sim")) return false;
    return true;
}

static Node *single(Node *n, const char *name) {
    Node *arg = n->b;
    if (!arg || arg->next || arg->name || arg->a->kind == SPREAD)
        error(n->token, "%s expects one positional argument", name);
    return arg->a;
}

static void component(Check *s, Components *items, Ref value, bool key) {
    Token *t = items->projection->site;
    Type type = unqualified(value.type);
    Record *r = record(type);
    if (r && r->tuple) {
        for (int j = 0; j < r->count; ++j)
            component(s, items, field_ref(value, r->fields[j]), key);
        return;
    }
    if (items->count == SAMPLE_FIELDS) error(t, "an observation supports at most %u fields", SAMPLE_FIELDS);
    if (sequence(type) || table_type(type)) {
        if (key) error(t, "use an explicit scalar projection for a collection grouping key");
        int length = slots(s, t, 1);
        emit(s, t, LENGTH, length, value.slot, 0, 0);
        value = reference(length, I32);
    } else if (r && r->tag_type) {
        if (r->module != s->module) {
            if (private_name(r->name)) error(t, "cannot observe a private type");
            for (int j = 0; j < r->count; ++j)
                if (private_name(r->fields[j].name)) error(t, "cannot observe private variants");
        }
        items->projection->shifts |= (uint64_t)r->inner_bits << (8 * items->count);
        value = reference(value.slot, r->tag_type);
    } else if (type != BOOL && !integer(type) && !floating(type)) {
        error(t, "cannot observe %s without an explicit projection", type_string(type));
    }
    if (floating(value.type)) items->projection->reals |= 1u << items->count;
    items->data[items->count++] = value;
}

static SampleOrder order(Type type) {
    if (floating(type)) return REAL_SAMPLE;
    if (integer(type)) return unsigned_type(type) ? UNSIGNED_SAMPLE : SIGNED_SAMPLE;
    if (sequence(type) || table_type(type)) return UNSIGNED_SAMPLE;
    return UNORDERED_SAMPLE;
}

static void objective(Check *s, Node *n, Projection *p, Components *items) {
    Node *expr = n->a;
    p->mode = SAMPLE_MAX;
    if (expr->kind == CALL && expr->a->kind == IDENT) {
        Token *name = expr->a->token;
        if (is(name, "min") || is(name, "max")) {
            if (is(name, "min")) p->mode = SAMPLE_MIN;
            expr = single(expr, name->text);
        }
    }
    Ref value_ref = value(s, expr, UNKNOWN);
    p->source = unqualified(value_ref.type);
    if (!integer(p->source) && !floating(p->source)) error(n->token, "target expects a numeric expression");
    component(s, items, value_ref, false);
    p->values = 1;
    if (n->b) {
        Ref key = value(s, n->b, UNKNOWN);
        p->grouping = unqualified(key.type);
        component(s, items, key, true);
        p->keys = items->count - 1;
    }
    if (n->c) {
        Ref bound = value(s, n->c, p->source);
        bound = convert(s, n->c->token, bound, p->source, false);
        if (!bound.known || (floating(bound.type) && real_bits(bound.bits) != real_bits(bound.bits)))
            error(n->c->token, "until requires a fixed numeric bound");
        p->limit = bound.bits;
        p->bounded = true;
    }
}

void sample_projection(Check *s, Node *n) {
    Instance *owner = s->instance;
    bool active = s->program->coverage != NULL;
    Instance scratch;
    Check inner = *s;
    if (!active) {
        scratch = *owner;
        scratch.first = scratch.last = NULL;
        inner.instance = &scratch;
    }
    inner.contract = P_ASSERT;
    Projection *p = allocate(sizeof(Projection));
    p->site = n->kind == METHOD ? n->name : n->token;
    Components items = {.projection = p};
    Instruction *before = inner.instance->last;
    if (n->kind == METHOD) {
        Ref v = value(&inner, single(n, "sim.track"), UNKNOWN);
        p->source = unqualified(v.type);
        p->shape = v.shape;
        component(&inner, &items, v, false);
        p->values = items.count;
    } else objective(&inner, n, p, &items);
    if (!p->values) error(p->site, "empty observation");
    p->order = order(p->source);
    projection_calls(p, before ? before->next : inner.instance->first);
    p->next = owner->projections;
    owner->projections = p;
    if (!active) {
        QueryFact *facts = scratch.query_facts, **link = &facts;
        while (*link != owner->query_facts) {
            QueryFact *fact = *link;
            if (fact->kind == Q_EXPRESSION) fact->slot = 0;
            else if (fact->kind != Q_REFERENCE) {
                *link = fact->next;
                continue;
            }
            link = &fact->next;
        }
        owner->query_facts = facts;
        return;
    }
    int first = slots(s, p->site, (int)items.count);
    for (unsigned j = 0; j < items.count; ++j) {
        Ref v = items.data[j];
        emit(s, p->site, COPY, first + (int)j, v.slot, 0, v.type);
    }
    emit(s, p->site, COV_SAMPLE, 0, first, 0, items.count)->projection = p;
}
