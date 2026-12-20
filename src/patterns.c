#include "check.h"
#include "native_ops.h"
#include "query.h"
#include <string.h>

typedef struct Exhaustiveness {
    bool full;
    uint64_t variants;
    int index, field;
    struct Exhaustiveness *nested, *next;
} Exhaustiveness;

typedef struct {
    Token *name;
    Ref value;
    Node *pattern;
    int storage;
} Binding;

typedef struct {
    Binding items[MAX_ARGS];
    int count;
    Node *current, *first;
    bool direct;
} Bindings;

typedef struct {
    Node *patterns[MAX_ARGS];
    Label *entries[MAX_ARGS];
    int count;
    bool direct;
} TagPlan;

static Exhaustiveness *child_coverage(Exhaustiveness *coverage, int index, int field) {
    if (!coverage) return NULL;
    for (Exhaustiveness *c = coverage->nested; c; c = c->next)
        if (c->index == index && c->field == field) return c;
    Exhaustiveness *child = allocate(sizeof(Exhaustiveness));
    child->next = coverage->nested;
    coverage->nested = child;
    child->index = index;
    child->field = field;
    return child;
}

static void bind_value(Check *s, Binding *item, Bindings *group, Token *t, Ref v, int storage) {
    if (item->pattern == group->current) error(t, "duplicate binding in pattern");
    Record *r = record(v.type);
    bool merged = r && r->tag_type && v.merged;
    if (storage && (v.shape || !payload_target(v.type))) storage = 0;
    if (!item->name) {
        if (group->current != group->first) error(t, "shared patterns must bind the same names");
        item->name = t;
        item->storage = storage;
        int dst = merged ? v.slot : storage && !group->first->next ? storage : slots(s, t, value_slots(v.type));
        item->value = reference(dst, v.type);
        item->value.shape = v.shape;
        item->value.merged = merged;
        ++group->count;
    } else if (item->value.type != v.type || item->value.shape != v.shape)
        error(t, "shared binding has incompatible types");
    else if (item->value.merged != merged || (merged && item->value.slot != v.slot))
        error(t, "shared patterns need the same merged union layout, use separate");
    else if (item->storage != storage) item->storage = 0;
    item->pattern = group->current;
    if (!merged && (!item->storage || group->first->next))
        emit(s, t, COPY, item->value.slot, v.slot, 0, v.type);
}

static int variant(Record *r, Token *t) {
    if (r && r->tag_type) {
        for (int j = 0; j < r->count; ++j)
            if (is(t, r->fields[j].name->text)) return j;
    }
    return -1;
}

static bool unrestricted(Node *part, Type type) {
    return part->kind == IDENT && variant(record(type), part->token) < 0;
}

static TagPlan *dispatch_tags(Check *s, Node *n, Ref subject) {
    Record *r = record(subject.type);
    if (!r || !r->tag_type || s->program->coverage || s->comptime_budget || s->unevaluated || s->proving) return NULL;
    int count = 0;
    for (Node *arm = n->b; arm; arm = arm->next) ++count;
    if (count <= 4) return NULL;
    TagPlan *plan = allocate(sizeof(*plan));
    plan->direct = true;
    plan->count = r->count;
    for (Node *arm = n->b; arm; arm = arm->next) {
        if (arm->c) plan->direct = false;
        for (Node *p = arm->b; p; p = p->next) {
            int index = variant(r, p->token);
            if (index < 0) {
                if (p->kind != IDENT || !is(p->token, "_")) return NULL;
                Label *entry = label();
                for (int j = 0; j < r->count; ++j) {
                    if (plan->entries[j]) continue;
                    plan->patterns[j] = p;
                    plan->entries[j] = entry;
                }
                continue;
            }
            Record *payload = record(r->fields[index].type);
            int j = 0;
            for (Node *part = p->a; part; part = part->next, ++j)
                if (j >= payload->count || !unrestricted(part, payload->fields[j].type))
                    plan->direct = false;
            if (plan->entries[index]) plan->direct = false;
            else {
                plan->patterns[index] = p;
                plan->entries[index] = label();
            }
        }
    }
    for (int j = 0; j < r->count; ++j)
        if (!plan->entries[j]) return NULL;
    Ref key = variant_key(s, n->token, subject);
    if (r->inner_bits)
        key = math_op(s, n->token, RIGHT, key, constant(s, n->token, key.type, r->inner_bits));
    int keys[MAX_ARGS];
    for (int j = 0; j < r->count; ++j)
        keys[j] = constant(s, n->token, key.type, r->fields[j].tag).slot;
    for (int j = 0; j < r->count; ++j) {
        unsigned kind = key.type | (EQ << 8) | TAG_ARM | (j ? 0 : TAG_FIRST);
        emit(s, n->token, IF_COMPARE, 0, key.slot, keys[j], kind)->target = plan->entries[j];
    }
    emit(s, n->token, FAIL, 0, 0, 0, E_ENCODING)->target = s->handler;
    return plan;
}

static void test_pattern(Check *s, Node *p, Ref v, int storage, Bindings *names, Label *miss,
                         Exhaustiveness *coverage) {
    Token *t = p->token;
    Record *r = record(v.type);
    if (coverage && coverage->full) error(t, "unreachable pattern");
    if (literal(p)) {
        Ref key = value(s, p, unqualified(v.type));
        Ref test = compare(s, t, EQ, v, key);
        jump(s, t, IF_FALSE, test.slot, miss);
        if (coverage && unqualified(v.type) == BOOL) {
            uint64_t bit = UINT64_C(1) << key.bits;
            if (coverage->variants & bit) error(t, "duplicate boolean pattern");
            coverage->variants |= bit;
            coverage->full = coverage->variants == 3;
        }
        return;
    }
    int index = variant(r, t);
    if (index < 0 && p->kind == IDENT && (is(t, "_") || p != names->current)) {
        if (!is(t, "_")) {
            int j = 0;
            while (j < names->count && !is(t, names->items[j].name->text)) ++j;
            if (j == MAX_ARGS) error(t, "too many pattern bindings");
            bind_value(s, &names->items[j], names, t, v, storage);
        }
        if (coverage) coverage->full = true;
        return;
    }
    if (index < 0) error(t, "unknown variant '%s' for %s", t->text, type_string(v.type));
    if (s->module != r->module && (private_name(r->name) || private_name(r->fields[index].name)))
        error(t, "private variant '%s'", t->text);
    uint64_t bit = UINT64_C(1) << index;
    if (coverage && (coverage->variants & bit)) error(t, "duplicate or unreachable variant '%s'", t->text);
    Field field = r->fields[index];
    if (s->program->querying) query_reference(s->program, s->instance, t, field.name, r->type);
    Record *payload = record(field.type);
    if (!names->direct || names->current != p)
        jump(s, t, IF_FALSE, variant_test(s, t, v, index).slot, miss);
    Ref active = field.merged ? reference(v.slot, field.type | (v.type & TAINT)) : field_ref(v, field);
    int count = 0, restricted = 0;
    for (Node *part = p->a; part; part = part->next) {
        if (count == payload->count) error(t, "too many fields in pattern");
        if (!unrestricted(part, payload->fields[count++].type)) ++restricted;
    }
    if (count < payload->count) error(t, "variant '%s' needs %d fields", t->text, payload->count);
    bool full = restricted == 0;
    int j = 0;
    for (Node *part = p->a; part; part = part->next, ++j) {
        Field member = payload->fields[j];
        if (s->module != r->module && private_name(member.name) && !is(part->token, "_"))
            error(part->token, "cannot read a private field");
        Exhaustiveness *child = restricted == 1 && !unrestricted(part, member.type)
                        ? child_coverage(coverage, index, j) : NULL;
        int at = storage ? storage + (field.merged ? 0 : field.offset) + member.offset : 0;
        Ref child_value = field_ref(active, member);
        child_value.merged = field.merged;
        test_pattern(s, part, child_value, at, names, miss, child);
        if (child && child->full) full = true;
    }
    if (coverage && full) {
        coverage->variants |= bit;
        coverage->full = coverage->variants == (UINT64_MAX >> (64 - r->count));
    }
}

static void check_arm(Check *s, Node *arm, Ref subject, Label *miss, Exhaustiveness *coverage, TagPlan *plan,
                      Variable *owner, int payload) {
    Bindings names = {.first = arm->b, .direct = plan && plan->direct};
    Label *accepted = label();
    for (Node *p = arm->b; p; p = p->next) {
        Label *next = p->next ? label() : miss;
        if (plan) {
            for (int j = 0; j < plan->count; ++j) {
                if (plan->patterns[j] != p) continue;
                bind_label(s, plan->entries[j]);
                break;
            }
        }
        names.current = p;
        test_pattern(s, p, subject, payload ? subject.slot : 0, &names, next, arm->c ? NULL : coverage);
        for (int j = 0; j < names.count; ++j)
            if (names.items[j].pattern != p) error(p->token, "shared patterns must bind the same names");
        if (p->next) {
            jump(s, p->token, JUMP, 0, accepted);
            bind_label(s, next);
        }
    }
    bind_label(s, accepted);
    for (int j = 0; j < names.count; ++j) {
        Binding item = names.items[j];
        if (item.storage) item.value.slot = item.storage;
        Variable *v = declare(s, item.name, item.value, !item.storage || item.value.merged || owner->immutable);
        if (item.storage) {
            v->owner = owner;
            v->payload = payload;
        } else v->pattern_copy = true;
    }
}

static Ref guard(Check *s, Node *source, Node *predicate_node) {
    while (source->kind == FIELD || source->kind == INDEX || source->kind == SLICE) source = source->a;
    Variable *v = source->kind == IDENT ? lookup(s, source->token, false) : NULL;
    while (v && v->owner) v = v->owner;
    bool immutable = v && v->immutable;
    if (v) v->immutable = true;
    Ref test = predicate(s, predicate_node);
    if (v) v->immutable = immutable;
    return test;
}

static Record *observed_union(Check *s, Type type) {
    Record *r = record(type);
    if (!r || !r->tag_type) return NULL;
    if (r->module == s->module) return r;
    if (private_name(r->name)) return NULL;
    for (int j = 0; j < r->count; ++j)
        if (private_name(r->fields[j].name)) return NULL;
    return r;
}

static void observe_match(Check *s, Node *node, Ref subject, Record *r, uint64_t mask, uint64_t role) {
    bool dynamic = (mask & (mask - 1)) != 0;
    if (dynamic && !subject.slot) fatal("missing tagged match subject");
    int slot = dynamic ? variant_key(s, node->token, subject).slot : 0;
    Instruction *site = emit(s, node->token, COV_MATCH, 0, slot, 0, role | (r ? r->type : 0));
    site->variant_mask = mask;
}

static uint64_t alternatives(Record *r) {
    return UINT64_MAX >> (64 - r->count);
}

static void observe_arm(Check *s, Node *arm, Ref subject, Record *r, uint64_t covered) {
    uint64_t mask = 0;
    if (r) {
        uint64_t remaining = alternatives(r) & ~covered;
        for (Node *p = arm->b; p; p = p->next) {
            int index = variant(r, p->token);
            mask |= index < 0 ? remaining : remaining & (UINT64_C(1) << index);
        }
    }
    observe_match(s, arm, subject, r, mask, MATCH_ARM_SITE);
}

void observe_success(Check *s, Node *n, Ref subject) {
    Record *r = observed_union(s, subject.type);
    if (!r) return;
    observe_match(s, n, subject, r, alternatives(r), 0);
    for (Node *arm = n->b; arm; arm = arm->next) {
        if (arm->mode != OK && arm->mode != OTHERWISE) continue;
        observe_match(s, arm, subject, r, alternatives(r), MATCH_SUCCESS_SITE);
        break;
    }
}

Ref match_value(Check *s, Node *n, Type expected, bool *exits) {
    Ref subject = variant_source(s, n->a, UNKNOWN);
    Variable *owner = NULL;
    int payload = open_payload(s, n->a, subject, &owner);
    if (!payload && !(subject.merged && record(subject.type) && record(subject.type)->tag_type))
        subject = snapshot(s, n->token, subject, false);
    Record *observed = instrument_match(s) ? observed_union(s, subject.type) : NULL;
    if (observed) observe_match(s, n, subject, observed, alternatives(observed), 0);
    TagPlan *plan = dispatch_tags(s, n, subject);
    Exhaustiveness coverage = {0};
    Join join = {.type = NEVER, .expected = expected};
    Type taint = subject.type & TAINT;
    Label *done = label();
    bool all_exit = true;
    int hottest = 0;
    for (Node *arm = n->b; arm; arm = arm->next)
        if (arm->preference > hottest) hottest = arm->preference;
    for (Node *arm = n->b; arm; arm = arm->next) {
        if (coverage.full) error(arm->token, "unreachable match arm");
        Label *miss = label();
        Variable *scope = s->vars;
        uint64_t covered = coverage.variants;
        check_arm(s, arm, subject, miss, &coverage, plan, owner, payload);
        if (arm->c) {
            Ref test = guard(s, n->a, arm->c);
            taint |= test.type & TAINT;
            jump_predicate(s, arm->token, IF_FALSE, arm->c, test, miss, 0);
            if (instrument_match(s)) s->instance->last->guard = true;
        }
        if (arm->preference < hottest) {
            Label *cold = label();
            cold->detached = miss->resume = true;
            jump(s, arm->token, JUMP, 0, cold);
            bind_label(s, cold);
            s->instance->last->token = arm->token;
        }
        if (instrument_match(s)) observe_arm(s, arm, subject, observed, covered);
        if (n->mode) {
            if (!statement(s, arm->a)) all_exit = false;
        } else join_arm(s, &join, arm->token, arm->a);
        leave(s, scope);
        jump(s, arm->token, JUMP, 0, done);
        bind_label(s, miss);
    }
    if (!coverage.full) {
        Record *r = record(subject.type);
        if (r && r->tag_type) {
            for (int j = 0; j < r->count; ++j)
                if (!(coverage.variants & (UINT64_C(1) << j)))
                    error(n->token, "non-exhaustive match, missing '%s'", r->fields[j].name->text);
        }
        error(n->token, "non-exhaustive match, add an unguarded '_' arm");
    }
    bind_label(s, done);
    if (exits) *exits = all_exit;
    return n->mode ? reference(0, NEVER) : join_result(s, &join, n->token, taint);
}
