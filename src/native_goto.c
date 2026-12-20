#include "check.h"
#include "context.h"
#include "native_ops.h"
#include "query.h"
#include <stdlib.h>

typedef struct {
    Token *name, *reference;
    Label *target, *redirect;
    Variable *vars;
    Loop *loop;
    bool bound;
} NamedLabel;

typedef struct JumpScope {
    struct JumpScope *outer;
    Instance *instance;
    Node *region;
    Variable *current;
    int count;
    NamedLabel labels[];
} JumpScope;

typedef struct {
    NamedLabel *name;
    Label *entry;
    int key;
    bool bridge;
} Destination;

static int order(const void *left, const void *right) {
    const NamedLabel *a = left, *b = right;
    int result = strcmp(a->name->text, b->name->text);
    if (result) return result;
    return (a->name->start > b->name->start) - (a->name->start < b->name->start);
}

static NamedLabel *find(JumpScope *scope, Token *name) {
    int lo = 0, hi = scope->count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        NamedLabel *entry = scope->labels + mid;
        int cmp = strcmp(entry->name->text, name->text);
        if (!cmp) return entry;
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static JumpScope *collect(Check *s, Node *block) {
    JumpScope *scope = allocate(sizeof(*scope) + (size_t)block->mode * sizeof(NamedLabel));
    scope->outer = s->jumps;
    scope->instance = s->instance;
    scope->region = s->jump_region;
    for (Node *child = block->a; child; child = child->next) {
        if (child->kind != GOTO_LABEL) continue;
        if (scope->count >= block->mode) fatal("invalid label count");
        NamedLabel *entry = scope->labels + scope->count++;
        entry->name = child->token;
        entry->target = label();
        entry->loop = s->loop;
        if (s->program->querying)
            query_reference(s->program, s->instance, child->token, child->token, VOID);
    }
    qsort(scope->labels, (size_t)scope->count, sizeof(NamedLabel), order);
    for (int j = 0; j < scope->count; ++j) {
        Token *token = scope->labels[j].name;
        if (j && is(token, scope->labels[j - 1].name->text)) error(token, "duplicate label '%s'", token->text);
        for (JumpScope *parent = scope->outer; parent; parent = parent->outer)
            if (find(parent, token)) error(token, "cannot shadow label '%s'", token->text);
    }
    return scope;
}

static _Noreturn void past_declaration(Token *name) {
    error(name, "goto to '%s' crosses a variable declaration", name->text);
}

bool labelled_block(Check *s, Node *block) {
    JumpScope *scope = collect(s, block);
    s->jumps = scope;
    Variable *outer = s->vars;
    bool exits = false;
    for (Node *child = block->a; child; child = child->next) {
        scope->current = s->vars;
        if (child->kind == GOTO_LABEL) {
            NamedLabel *entry = find(scope, child->token);
            if (!entry || entry->bound) fatal("invalid label binding");
            if (entry->reference && entry->vars != s->vars) past_declaration(entry->reference);
            entry->vars = s->vars;
            entry->bound = true;
            emit(s, child->token, LABEL, 0, 0, 0, exits ? GOTO_DIRECT : 0)->target = entry->target;
            exits = false;
        } else {
            if (exits) error(child->token, "unreachable statement");
            exits = statement(s, child);
        }
    }
    leave(s, outer);
    s->jumps = scope->outer;
    return exits;
}

static NamedLabel *resolve_label(Check *s, Token *name) {
    for (JumpScope *scope = s->jumps; scope; scope = scope->outer) {
        NamedLabel *entry = find(scope, name);
        if (!entry) continue;
        if (scope->instance != s->instance || scope->region != s->jump_region)
            error(name, "goto cannot cross a handler or protected region");
        if (entry->bound) s->instance->repeated_arrays = true;
        else {
            if (entry->reference && scope->current != entry->vars) past_declaration(entry->reference);
            entry->vars = scope->current;
        }
        if (!entry->reference) entry->reference = name;
        if (s->program->querying) query_reference(s->program, s->instance, name, entry->name, VOID);
        return entry;
    }
    error(name, "unknown or inaccessible label '%s' in this function", name->text);
}

static void transfer(Check *s, Token *token, NamedLabel *target, uint64_t kind) {
    for (Loop *loop = s->loop; loop != target->loop; loop = loop->outer) {
        if (!loop) error(token, "goto cannot enter a loop");
        loop->breaks = true;
        invariants(s, loop->node);
    }
    if (target->bound && s->context) charge_work(s, token);
    for (Variable *v = s->vars; v != target->vars; v = v->next) {
        if (!v) past_declaration(token);
        if (++s->jump_steps > MAX_SLOTS * 8) error(token, "goto scope cleanup exceeds the function limit");
        emit(s, token, END_BINDING, v->ref.slot, 0, 0, 0);
    }
    emit(s, token, JUMP, 0, 0, 0, kind)->target = target->target;
}

static Ref selector(Check *s, Node *node, unsigned count, Record **tags) {
    Ref key = value(s, node, UNKNOWN);
    Record *r = record(key.type);
    if (r && r->tag_type) {
        if (count != (unsigned)r->count)
            error(node->token, "goto requires one label per variant of %s", type_string(key.type));
        for (int j = 0; j < r->count; ++j) {
            if (record(r->fields[j].type)->count)
                error(node->token, "goto index variants cannot have payloads");
            if (s->module != r->module && (private_name(r->name) || private_name(r->fields[j].name)))
                error(node->token, "goto cannot dispatch private variants");
        }
        *tags = r;
        return reference(key.slot, r->tag_type);
    }
    if (!integer(key.type) || (key.type & WRAP))
        error(node->token, "goto requires a checked integer index or a payload-free union");
    if (node->kind == UNARY && literal(node) && node->a->token->kind == NUMBER) {
        if (!key.bits) error(node->token, "negative zero is not a valid index");
        key = constant(s, node->token, I64, key.bits + count);
    }
    key.type = unsigned_type(key.type) ? U64 : I64;
    return key;
}

void checked_goto(Check *s, Node *n) {
    Token *t = n->token;
    if (!n->a) {
        transfer(s, t, resolve_label(s, n->b->token), GOTO_DIRECT);
        return;
    }
    unsigned count = 0;
    for (Node *name = n->b; name; name = name->next) ++count;
    if (!count || count >= MAX_SLOTS) error(t, "goto table exceeds the function limit");
    Record *tags = NULL;
    Ref key = selector(s, n->a, count, &tags);
    Destination *destinations = allocate(count * sizeof(*destinations));
    unsigned j = 0;
    for (Node *name = n->b; name; name = name->next, ++j) {
        NamedLabel *target = resolve_label(s, name->token);
        bool covered = s->program->coverage;
        bool plain = target->vars == s->vars && target->loop == s->loop && !covered &&
                     (!target->bound || !s->context || !metered(s));
        Label *entry = plain ? target->target : target->redirect;
        bool bridge = !entry;
        if (bridge) {
            entry = label();
            if (!covered) target->redirect = entry;
        }
        uint64_t raw = tags ? tags->fields[j].tag : j;
        Ref value = constant(s, t, key.type, raw);
        destinations[j] = (Destination){target, entry, value.slot, bridge};
    }
    for (j = 0; j < count; ++j) {
        Destination d = destinations[j];
        uint64_t kind = key.type | (EQ << 8) | TAG_ARM | (j ? 0 : TAG_FIRST);
        if (!tags) kind |= INDEX_ARM | ((uint64_t)count << 32);
        Instruction *arm = emit(s, t, IF_COMPARE, 0, key.slot, d.key, kind);
        arm->target = d.entry;
        if (!tags && key.known) arm->direction = key.bits == j ? ONLY_JUMP : ONLY_NEXT;
    }
    if (tags) emit(s, t, FAIL, 0, 0, 0, E_ENCODING)->target = s->handler;
    else {
        Instruction *failure = emit(s, t, FAIL, 0, 0, 0, P_INDEX);
        failure->reasons = 1u << P_INDEX;
        fallible(s, failure, PANIC);
    }
    for (j = 0; j < count; ++j) {
        Destination d = destinations[j];
        if (!d.bridge) continue;
        d.name->redirect = NULL;
        bind_label(s, d.entry);
        transfer(s, t, d.name, GOTO_INDEXED | ((uint64_t)j << 8));
    }
}
