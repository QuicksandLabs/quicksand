#include "context.h"
#include "native_target.h"
#include "context_db.h"
#include "check.h"
#include "query.h"
#include "trial.h"
#include <string.h>

typedef struct ContextPath {
    Scope *scope;
    struct ContextPath *outer;
} ContextPath;

typedef struct Guard {
    unsigned kind;
    int node, boundary;
    Loop *loop;
    Variable *borrowed;
    struct Guard *outer;
    ThreadGroup *group;
    Label *handler, *failed;
    unsigned handled;
    int checkpoint;
} Guard;

typedef struct Requirement {
    Binding *binding;
    Function *mock;
    struct Requirement *next;
    Token *operation;
} Requirement;

struct ContextUse {
    ContextPath *path;
    Scope *installation;
    Function *original;
    Instance *callee;
    Dispatch *table;
    Context *entered;
    Binding *binding;
    Requirement *requirements;
    Token *operation;
    unsigned slot;
    ContextUse *next;
};

typedef struct Rule {
    Binding *binding;
    struct Rule *next;
    bool pinned;
} Rule;

struct Context {
    Binding *slots[SLOT_COUNT];
    Binding *pinned[SLOT_COUNT];
    Rule *qualified, *handlers;
    Mock *mocks;
    Binding *exited;
    Context *next;
};

typedef struct Transition {
    Context *base, *result;
    Scope *scope;
    struct Transition *next;
} Transition;

struct Contexts {
    Scope **scopes;
    int count, capacity;
    Context *active;
    Transition *transitions;
    unsigned provided; // slots that some scope gives a provider
    bool budget, simulated;
};

static const char *const slot_names[] = {"rand", "alloc", "io", "budget", "authority", "cpu", "sched"};

Constraint *constraint(Program *p, Function *f) {
    if (!f->constraint) {
        f->constraint = allocate(sizeof(Constraint));
        f->constraint->limit = 64;
    }
    p->has_context = true;
    return f->constraint;
}

Scope *new_scope(Program *p, Module *module, Token *t) {
    p->has_context = true;
    if (!p->contexts) p->contexts = allocate(sizeof(Contexts));
    Contexts *all = p->contexts;
    if (all->count == 4096) error(t, "too many override scopes");
    if (all->count == all->capacity) {
        all->capacity = all->capacity ? 2 * all->capacity : 16;
        Scope **list = allocate(sizeof(Scope *) * (size_t)all->capacity);
        if (all->count) memcpy(list, all->scopes, sizeof(Scope *) * (size_t)all->count);
        all->scopes = list;
    }
    Scope *scope = allocate(sizeof(Scope));
    scope->module = module;
    scope->index = all->count;
    scope->token = t;
    all->scopes[all->count++] = scope;
    return scope;
}

bool builtin_slot(Token *name) {
    for (unsigned j = 0; j < SLOT_COUNT; ++j)
        if (is(name, slot_names[j])) return true;
    return false;
}

unsigned slot_index(Token *name) {
    for (unsigned j = 0; j < SLOT_COUNT; ++j)
        if (is(name, slot_names[j])) return j;
    if (is(name, "clock") || is(name, "log") ||
        is(name, "thread") || is(name, "trace") || is(name, "metrics"))
        unsupported(name, "this implementation slot");
    error(name, "unknown slot '%s'", name->text);
}

static Module *lookup_module(Module *m, Token *alias) {
    for (Import *i = m->imports; i; i = i->next) {
        if (!i->qualified || !i->module || !is(alias, i->alias->text)) continue;
        i->used = true;
        return i->module;
    }
    error(alias, "unknown module '%s'", alias->text);
}

static Scope *qualified_scope(Contexts *all, Scope *site, Binding *key) {
    Module *module = key->module ? lookup_module(site->module, key->module) : NULL;
    Scope *found = NULL;
    for (int j = 0; j < all->count; ++j) {
        Scope *scope = all->scopes[j];
        if (!scope->name || !is(key->scope, scope->name->text)) continue;
        if (scope->module != site->module && private_name(scope->name)) continue;
        if (module && scope->module != module) continue;
        if (found) error(key->scope, "ambiguous scope '%s' in %s and %s, qualify the module",
                         key->scope->text, found->module->source.path, scope->module->source.path);
        found = scope;
    }
    if (!found) error(key->scope, "unknown override scope '%s'", key->scope->text);
    for (Binding *b = found->bindings; b; b = b->next)
        if (!b->scope && b->kind == key->kind && (b->kind != HANDLER_SLOT || is(b->slot, key->slot->text)))
            return found;
    error(key->slot, "scope '%s' does not bind '%s'", key->scope->text, key->slot->text);
}

static Function *lookup_provider(Module *m, Token *name) {
    Function *f = resolve(m, name);
    if (f) return f;
    for (Import *i = m->imports; i; i = i->next) {
        if (i->qualified || !i->module || !is(name, i->alias->text)) continue;
        i->used = true;
        return resolve_public(i->module, name);
    }
    return NULL;
}

static bool constructor(Node *expr, const char *name) {
    return expr && expr->kind == CALL && expr->a->kind == IDENT && is(expr->a->token, name);
}

Node *work_allowance_input(Node *expr) {
    if (constructor(expr, "Budget")) {
        Node *arg = expr->b;
        if (!arg || arg->next || !arg->name || !is(arg->name, "fuel"))
            error(expr->token, "expected Budget(fuel = Fuel(units))");
        expr = arg->a;
    }
    if (expr->kind == IDENT) return expr;
    if (!constructor(expr, "Fuel") || !expr->b || expr->b->next || expr->b->name)
        error(expr->token, "expected a work allowance Fuel(units)");
    return expr;
}

static void validate_provider(Scope *scope, Binding *b) {
    Node *value = b->expression;
    switch (b->kind) {
    case HANDLER_SLOT: {
        Record *r = NULL;
        if (value && value->kind == CALL && value->a->kind == IDENT && !value->a->name)
            r = find_record(scope->module, value->a->token);
        else if (value && value->kind == METHOD && value->a->kind == IDENT) {
            Module *source = lookup_module(scope->module, value->a->token);
            if (source) r = find_record(source, value->name);
        }
        if (!r || !r->arms) slot_index(b->slot);
        if (scope == scope->module->defaults) unsupported(b->slot, "a module-level handler");
        b->handler = r;
        break;
    }
    case SCHED_SLOT: {
        if (b->simulated_threads) break;
        if (scope == scope->module->defaults || b->scope) error(b->slot, "a scheduler needs a local apply block");
        bool plain = constructor(value, "Scheduler");
        bool qualified = value->kind == METHOD && value->a->kind == IDENT && is(value->name, "Scheduler");
        bool found = false;
        for (Import *i = scope->module->imports; i; i = i->next) {
            if (!i->standard || !is(i->standard, "sched")) continue;
            if ((plain && !i->qualified && is(i->alias, "Scheduler")) ||
                (qualified && i->qualified && is(i->alias, value->a->token->text)))
                i->used = found = true;
        }
        if (!plain && !found) error(b->slot, "expected Scheduler() or Scheduler(threads = count)");
        Node *arg = value->b;
        if (arg && (!arg->name || !is(arg->name, "threads") || arg->next))
            error(arg->token, "expected Scheduler() or Scheduler(threads = count)");
        break;
    }
    case RANDOM_SLOT:
        if (!b->provider && value->kind == IDENT)
            b->provider = lookup_provider(scope->module, value->token);
        if (!b->provider && value->kind == FIELD && value->a->kind == IDENT)
            b->provider = resolve_public(lookup_module(scope->module, value->a->token), value->name);
        if (!b->provider || b->provider->count || (b->provider->result && b->provider->result != I32))
            error(b->slot, "rand needs a zero-argument provider returning int");
        break;
    case ALLOC_SLOT:
        if (b->region == SCOPE_POOL) break;
        if ((value->kind == IDENT && is(value->token, "arena")) ||
            (constructor(value, "arena") && !value->b)) {
            b->region = SCOPE_ARENA;
        } else if ((value->kind == IDENT && is(value->token, "lwmalloc")) || constructor(value, "lwmalloc")) {
            if (value->kind == CALL && value->b) {
                Node *arg = value->b;
                if (arg->next || !arg->name || !is(arg->name, "threaded") || arg->a->kind != LITERAL ||
                    (!is(arg->a->token, "true") && !is(arg->a->token, "false")))
                    error(arg->token, "lwmalloc expects threaded = true or threaded = false");
                b->threaded = arg->a->token;
            }
            for (Import *i = scope->module->imports; i; i = i->next)
                if (!i->qualified && i->standard && is(i->alias, "lwmalloc")) i->used = true;
        } else if (value->kind == METHOD && value->a->kind == IDENT && is(value->a->token, "alloc")) {
            Node *args = value->b;
            if (is(value->name, "interleaved") && !args) b->region = SCOPE_INTERLEAVE;
            else if (is(value->name, "on") && args && !args->next && !args->name) {
                if ((scope == scope->module->defaults || b->target) && !literal(args->a))
                    error(value->token, "file and targeted alloc.on bindings require a literal node");
                b->region = SCOPE_NODE;
            } else error(value->name, "expected alloc.on(node) or alloc.interleaved()");
        } else unsupported(value->token, "this allocator");
        break;
    case IO_SLOT:
        if (value->kind != IDENT) unsupported(value->token, "io provider expression");
        if (!is(value->token, "stdio")) b->source = lookup_module(scope->module, value->token);
        else for (Import *i = scope->module->imports; i; i = i->next)
            if (i->qualified && i->standard && is(i->alias, "stdio")) i->used = true;
        break;
    case BUDGET_SLOT: {
        Node *fuel = work_allowance_input(value);
        if (scope->module->defaults == scope && (fuel->kind == IDENT || !literal(fuel->b->a)))
            error(value->token, "a file-level budget needs a literal work allowance");
        break;
    }
    case AUTHORITY_SLOT:
        if (scope == scope->module->defaults)
            error(b->slot, "authority requires a capability in a block");
        break;
    case CPU_SLOT:
        if (value->kind != METHOD || value->a->kind != IDENT || !is(value->a->token, "cpu") ||
            !is(value->name, "limit") || !value->b || value->b->next || value->b->name ||
            value->b->a->kind != IDENT) error(b->slot, "cpu requires cpu.limit(level)");
        b->cpu = is(value->b->a->token, "v1") ? PROFILE_DEFAULT : profile_name(value->b->a->token);
        if (b->cpu > PROFILE_V4) error(b->slot, "cpu.limit requires an x86-64 level");
        break;
    default:
        unsupported(b->slot, "this scope restriction");
    }
}

static void validate_mock(Program *p, Module *module, Mock *m) {
    Function *f = m->replacement;
    Function *original = lookup_provider(module, f->name);
    if (!original) error(f->name, "mock of unknown function '%s'", f->name->text);
    if (original->count != f->count) error(f->name, "mock parameter count does not match");
    if (original->contracts) unsupported(f->name, "mock of a function with contracts");
    if (original->scheme && original->scheme->dimensions) unsupported(f->name, "mock with generic sizes");
    if (f->scheme) error(f->name, "a mock cannot add type constraints");
    f->scheme = original->scheme;
    for (int j = 0; j < f->count; ++j) {
        Param param = original->params[j], *mock = &f->params[j];
        if (!is(mock->name, param.name->text) || (mock->type && (mock->type != param.type || mock->atomic != param.atomic)) ||
            mock->value || mock->copy != param.copy || mock->rest != param.rest || mock->shape != param.shape)
            error(mock->name, "mock must match parameter '%s'", param.name->text);
        mock->type = param.type;
        mock->atomic = param.atomic;
        mock->value = param.value;
    }
    f->result = original->result;
    f->outcomes = original->outcomes;
    f->reason_mask = original->reason_mask;
    f->outcome_row = original->outcome_row;
    Constraint *options = constraint(p, f);
    options->mock_original = original;
    if (original->constraint) {
        options->effects = original->constraint->effects;
        options->allowed = original->constraint->allowed;
        options->limit = original->constraint->limit;
    }
    m->original = original;
}

void prepare_contexts(Program *p) {
    Contexts *all = p->contexts;
    if (!all) return;
    for (int j = 0; j < all->count; ++j) {
        Scope *scope = all->scopes[j];
        for (Binding *b = scope->bindings; b; b = b->next) {
            if (b->scope && !is(b->scope, "*")) b->target = qualified_scope(all, scope, b);
            if (b->target == scope) error(b->slot, "scope cannot override itself");
            for (Binding *other = scope->bindings; other != b; other = other->next) {
                if (other->kind == b->kind && other->target == b->target && !!other->scope == !!b->scope &&
                    (b->kind != HANDLER_SLOT || is(other->slot, b->slot->text)))
                    error(b->slot, "duplicate override for '%s'", b->slot->text);
            }
            validate_provider(scope, b);
            if (b->kind == BUDGET_SLOT) all->budget = true;
            if (b->simulated_threads) all->simulated = true;
            if (b->kind == IO_SLOT ? b->source != NULL : b->provider != NULL) all->provided |= 1u << b->kind;
        }
    }
    for (Module *m = p->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            if (!f->constraint) continue;
            for (Mock *mock = f->constraint->mocks; mock; mock = mock->next) validate_mock(p, m, mock);
        }
    }
}

static Binding *qualified(Context *c, Scope *scope, unsigned slot) {
    for (Rule *r = c->qualified; r; r = r->next)
        if (r->binding->target == scope && r->binding->kind == slot) return r->binding;
    return NULL;
}

static Binding *qualified_handler(Context *c, Scope *scope, Token *name) {
    for (Rule *r = c->qualified; r; r = r->next)
        if (r->binding->kind == HANDLER_SLOT && r->binding->target == scope && is(r->binding->slot, name->text))
            return r->binding;
    return NULL;
}

static Binding *pinned_handler(Context *c, Token *name) {
    for (Rule *r = c->handlers; r; r = r->next)
        if (r->pinned && is(r->binding->slot, name->text)) return r->binding;
    return NULL;
}

static bool same_rules(Rule *x, Rule *y) {
    while (x && y) {
        if (x->binding != y->binding || x->pinned != y->pinned) return false;
        x = x->next;
        y = y->next;
    }
    return x == y;
}

static bool same_context(Context *a, Context *b) {
    if (a->mocks != b->mocks || a->exited != b->exited) return false;
    for (unsigned j = 0; j < SLOT_COUNT; ++j)
        if (a->slots[j] != b->slots[j] || a->pinned[j] != b->pinned[j]) return false;
    return same_rules(a->qualified, b->qualified) && same_rules(a->handlers, b->handlers);
}

static Context *intern_context(Contexts *all, Context *candidate) {
    for (Context *at = all->active; at; at = at->next)
        if (same_context(candidate, at)) return at;
    Context *result = allocate(sizeof(Context));
    *result = *candidate;
    result->next = all->active;
    all->active = result;
    return result;
}

Context *bind_scope(Program *p, Context *base, Scope *scope) {
    if (!scope) return base;
    Contexts *all = p->contexts;
    for (Transition *t = all->transitions; t; t = t->next)
        if (t->base == base && t->scope == scope) return t->result;
    Context c = {0};
    if (base) c = *base;
    if (scope->exit) {
        if (scope->exit->handler->continuation_cells) c.exited = scope->exit;
        for (Rule *r = c.handlers; r; r = r->next) {
            if (r->binding != scope->exit) continue;
            c.handlers = r->next;
            break;
        }
    }
    for (Binding *b = scope->bindings; b; b = b->next) {
        unsigned slot = b->kind;
        if (slot == HANDLER_SLOT) {
            Rule *r = allocate(sizeof(Rule));
            if (b->target) {
                if (qualified_handler(&c, b->target, b->slot)) continue;
                *r = (Rule){b, c.qualified, false};
                c.qualified = r;
                continue;
            }
            Binding *pinned = pinned_handler(&c, b->slot);
            Binding *outer = pinned ? pinned : b->scope ? NULL : qualified_handler(&c, scope, b->slot);
            *r = (Rule){outer ? outer : b, c.handlers, pinned || scope->test || b->scope};
            c.handlers = r;
            continue;
        }
        if (slot == CPU_SLOT && !b->target && c.slots[slot] && c.slots[slot]->cpu <= b->cpu) continue;
        if (!scope->test && c.pinned[slot]) {
            if ((b->region || slot == CPU_SLOT) && !b->target) c.slots[slot] = b;
            continue;
        }
        if (scope->test || (b->scope && !b->target)) {
            c.pinned[slot] = c.slots[slot] = b;
        } else if (b->target) {
            if (qualified(&c, b->target, slot)) continue;
            Rule *r = allocate(sizeof(Rule));
            *r = (Rule){b, c.qualified, false};
            c.qualified = r;
        } else {
            Binding *outer = qualified(&c, scope, slot);
            Binding *selected = outer ? outer : b;
            if (slot != CPU_SLOT || !c.slots[slot] || c.slots[slot]->cpu > selected->cpu)
                c.slots[slot] = selected;
        }
    }
    Context *result = intern_context(all, &c);
    Transition *t = allocate(sizeof(Transition));
    *t = (Transition){base, result, scope, all->transitions};
    all->transitions = t;
    return result;
}

Instance *mock_contract(Program *p, Function *f, Type *args, int depth, Context *context, unsigned profile) {
    Function *original = f->constraint->mock_original;
    if (!original || explicit_result(f)) return NULL;
    if (context && context->mocks) {
        Context baseline = *context;
        baseline.mocks = NULL;
        context = intern_context(p->contexts, &baseline);
    }
    return specialize_profile(p, original, args, depth, context, profile);
}

void check_mocks(Program *p, Instance *test) {
    Constraint *options = test->function->constraint;
    if (!options) return;
    for (Mock *m = options->mocks; m; m = m->next) {
        Function *f = m->replacement;
        if (f->specializations) continue;
        Type types[MAX_ARGS];
        int j = 0;
        while (j < f->count && f->params[j].type) {
            types[j] = f->params[j].type;
            ++j;
        }
        if (j == f->count) specialize_profile(p, f, types, 0, test->context, test->profile);
    }
}

Context *function_context(Program *p, Function *f, Context *context) {
    context = bind_scope(p, context, f->module->defaults);
    if (f->test && f->constraint) {
        context = bind_scope(p, context, f->constraint->settings);
        if (f->constraint->mocks) {
            Context test = context ? *context : (Context){0};
            test.mocks = f->constraint->mocks;
            context = intern_context(p->contexts, &test);
        }
    }
    return context;
}

bool context_has_mocks(Context *context) {
    return context && context->mocks;
}

static Function *resolved(Context *c, Function *f) {
    if (c) {
        for (Mock *m = c->mocks; m; m = m->next)
            if (m->original == f) return m->replacement;
    }
    return f;
}

Function *context_function(Check *s, Function *f) {
    return resolved(s->context, f);
}

static ContextUse *use(Check *s) {
    ContextUse *u = allocate(sizeof(ContextUse));
    u->path = s->path;
    u->next = s->instance->uses;
    s->instance->uses = u;
    return u;
}

static HandlerArm *handler_arm(Context *c, Token *operation, Binding **binding);

static void note_unhandled(Instance *i, Token *operation, Token *site, Function *via) {
    for (Unhandled *u = i->unhandled; u; u = u->next)
        if (is(u->operation, operation->text)) return;
    Unhandled *u = allocate(sizeof(Unhandled));
    *u = (Unhandled){operation, site, via, i->unhandled};
    i->unhandled = u;
}

static bool handled_outside(Check *s, Token *operation) {
    Binding *here = NULL, *entry = NULL;
    handler_arm(s->context, operation, &here);
    handler_arm(s->instance->context, operation, &entry);
    return here && here == entry;
}

Binding *active_abort(Check *s, Token *site, Token *operation) {
    Binding *b = NULL;
    HandlerArm *arm = s->program->contexts ? handler_arm(s->context, operation, &b) : NULL;
    if (!arm || !arm->function->abortive) return NULL;
    if (!b->abort || b->abort_instance != s->instance)
        unsupported(site, format("pulling a stored generator whose handler arm for '%s' may not resume, outside that arm's apply block",
                                 operation->text));
    return b;
}

bool aborts_here(Check *s) {
    for (Rule *r = s->program->contexts && s->context ? s->context->handlers : NULL; r; r = r->next)
        if (r->binding->abort && r->binding->abort_instance == s->instance) return true;
    return false;
}

bool aborting_operation(Check *s, Token *operation) {
    Binding *b = NULL;
    HandlerArm *arm = s->program->contexts ? handler_arm(s->context, operation, &b) : NULL;
    return arm && arm->function->abortive && b->abort && b->abort_instance == s->instance;
}

Function *keeping_arm(Check *s, Token *operation) {
    Binding *b = NULL;
    HandlerArm *arm = s->program->contexts ? handler_arm(s->context, operation, &b) : NULL;
    return arm && arm->function->keeps ? arm->function : NULL;
}

static bool context_has(Context *c, Binding *b) {
    for (Rule *r = c ? c->handlers : NULL; r; r = r->next)
        if (r->binding == b) return true;
    return false;
}

static Binding *uncalled_arm_binding(Check *s, Record *handler);

static bool same_bindings(Rule *a, Rule *b) {
    for (; a && b; a = a->next, b = b->next)
        if (a->binding != b->binding) return false;
    return !a && !b;
}

static unsigned rule_count(Rule *r) {
    unsigned count = 0;
    for (; r; r = r->next) ++count;
    return count;
}

static Context *inner_from_arm(Binding *b, Context *arm) {
    for (unsigned j = 0; j < b->inner_count; ++j) {
        Rule *r = b->inners[j]->handlers;
        while (r && r->binding != b) r = r->next;
        if (r && same_bindings(r->next, arm->handlers)) return b->inners[j];
    }
    return b->inner;
}

static Context *inner_from_body(Binding *b, Context *at) {
    unsigned count = rule_count(at->handlers);
    for (unsigned j = 0; j < b->inner_count; ++j) {
        unsigned own = rule_count(b->inners[j]->handlers);
        if (own > count) continue;
        Rule *r = at->handlers;
        for (unsigned k = own; k < count; ++k) r = r->next;
        if (same_bindings(r, b->inners[j]->handlers)) return b->inners[j];
    }
    return b->inner;
}

Context *continuation_context(Check *s, Token *site) {
    (void)site;
    if (s->context && s->context->exited && s->context->exited->inner) return inner_from_arm(s->context->exited, s->context);
    for (Rule *r = s->context ? s->context->handlers : NULL; r; r = r->next)
        if (r->binding->inner) return inner_from_body(r->binding, s->context);
    Record *owner = binding_function(s)->handler_owner;
    Binding *uncalled = owner ? uncalled_arm_binding(s, owner) : NULL;
    return uncalled && uncalled->inner ? uncalled->inner : s->context;
}

static Binding *uncalled_arm_binding(Check *s, Record *handler) {
    if (binding_function(s)->handler_owner != handler || (s->context && s->context->exited)) return NULL;
    for (int j = 0; s->program->contexts && j < s->program->contexts->count; ++j)
        for (Binding *b = s->program->contexts->scopes[j]->bindings; b; b = b->next)
            if (b->kind == HANDLER_SLOT && b->handler == handler) return b;
    return NULL;
}

bool binding_active(Check *s, Binding *b) {
    return context_has(s->context, b) || (s->context && s->context->exited == b) || uncalled_arm_binding(s, b->handler) == b;
}

Binding *continuation_binding(Check *s, Record *handler) {
    for (Rule *r = s->context ? s->context->handlers : NULL; r; r = r->next)
        if (r->binding->handler == handler) return r->binding;
    Binding *exited = s->context ? s->context->exited : NULL;
    return exited && exited->handler == handler ? exited : uncalled_arm_binding(s, handler);
}

typedef struct LocalHandlers {
    Record *handler;
    struct LocalHandlers *outer;
} LocalHandlers;

static bool arm_named(Record *r, Token *operation) {
    for (HandlerArm *arm = r->arms; arm; arm = arm->next)
        if (is(arm->function->start, operation->text)) return true;
    return false;
}

static bool fits_context(Program *p, Context *context, Function *at, Node *n, LocalHandlers *local, unsigned depth) {
    for (; n && depth < 48; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == APPLY) {
            LocalHandlers *inner = local;
            LocalHandlers frames[16];
            unsigned used = 0;
            for (Binding *b = context_scope(p, n)->bindings; b; b = b->next)
                if (b->kind == HANDLER_SLOT && used < 16) {
                    frames[used] = (LocalHandlers){b->handler, inner};
                    inner = &frames[used++];
                }
            if (!fits_context(p, context, at, n->a, inner, depth + 1)) return false;
            continue;
        }
        if (n->kind == PERFORM) {
            bool handled = false;
            for (LocalHandlers *h = local; h && !handled; h = h->outer) handled = arm_named(h->handler, n->name);
            Binding *b = NULL;
            if (!handled && !handler_arm(context, n->name, &b)) return false;
        }
        if (n->kind == CALL && n->a && n->a->kind == IDENT) {
            Function *f = resolve(at->module, n->a->token);
            if (f && f != at && f->body && !f->yields && !f->receiver && !f->member && depth < 24 &&
                !fits_context(p, context, f, f->body, local, depth + 1))
                return false;
        }
        if (!fits_context(p, context, at, n->a, local, depth + 1) || !fits_context(p, context, at, n->b, local, depth + 1) ||
            !fits_context(p, context, at, n->c, local, depth + 1) || !fits_context(p, context, at, n->d, local, depth + 1))
            return false;
    }
    return true;
}

bool step_fits(Check *s, Function *f, Context *context) {
    return fits_context(s->program, context, f, f->body, NULL, 0);
}

bool operation_handled(Check *s, Token *operation) {
    Binding *b = NULL;
    return s->program->contexts && handler_arm(s->context, operation, &b);
}

void remember_call(Check *s, Function *original, Instance *callee) {
    if (!s->program->contexts) return;
    ContextUse *u = use(s);
    u->original = original;
    u->callee = callee;
    u->entered = function_context(s->program, callee->function, s->context);
    Token *site = s->instance->last ? s->instance->last->token : callee->function->name;
    for (Unhandled *x = callee->unhandled; x; x = x->next)
        if (handled_outside(s, x->operation)) note_unhandled(s->instance, x->operation, site, original);
}

void remember_view_call(Check *s, Dispatch *table) {
    ContextUse *u = use(s);
    u->table = table;
    u->entered = s->context;
}

void resolve_view_calls(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        ContextUse **link = &i->uses;
        while (*link) {
            ContextUse *u = *link;
            Dispatch *d = u->table;
            if (!d) {
                link = &u->next;
                continue;
            }
            *link = u->next;
            Check s = {.program = p, .instance = i, .path = u->path, .context = u->entered};
            for (size_t j = 0; j < d->count; ++j)
                remember_call(&s, d->targets[j]->function, d->targets[j]);
        }
    }
}

static Binding *selected(Context *c, unsigned slot) {
    return c ? c->slots[slot] : NULL;
}

/* Read an already selected binding without recording a concrete use or
 * altering any runtime context. Principal inference uses it only when
 * the exact enclosing specialization context is known. */
const Binding *context_principal_binding(Context *context, unsigned slot) {
    if (slot >= SLOT_COUNT) fatal("invalid principal context slot");
    return selected(context,slot);
}

static HandlerArm *handler_arm(Context *c, Token *operation, Binding **binding) {
    for (Rule *r = c ? c->handlers : NULL; r; r = r->next) {
        for (HandlerArm *arm = r->binding->handler->arms; arm; arm = arm->next) {
            if (!is(arm->operation, operation->text)) continue;
            if (binding) *binding = r->binding;
            return arm;
        }
    }
    if (binding) *binding = NULL;
    return NULL;
}

Context *context_principal_scope(Program *p, Context *context, Scope *scope) {
    return bind_scope(p, context, scope);
}

Function *context_principal_arm(Program *p, Context *context, Token *operation, Context **outer) {
    if (!p->contexts || !context) return NULL;
    Binding *binding = NULL;
    HandlerArm *arm = handler_arm(context, operation, &binding);
    if (!arm) return NULL;
    Context trimmed = *context;
    for (Rule *r = context->handlers; r; r = r->next) {
        if (r->binding != binding) continue;
        trimmed.handlers = r->next;
        *outer = intern_context(p->contexts, &trimmed);
        return arm->function;
    }
    fatal("selected principal handler is absent from its context");
}

static Binding *handler_choice(Context *c, Token *operation) {
    Binding *b;
    handler_arm(c, operation, &b);
    return b;
}

Function *perform_arm(Check *s, Node *n, HandlerExit *saved) {
    Binding *b = NULL;
    HandlerArm *arm = s->program->contexts ? handler_arm(s->context, n->name, &b) : NULL;
    if (s->program->contexts) {
        ContextUse *u = use(s);
        u->slot = HANDLER_SLOT;
        u->operation = n->name;
        u->binding = b;
    }
    if (!arm) error(n->name, "no enclosing handler accepts '%s'", n->name->text);
    if (handled_outside(s, n->name)) note_unhandled(s->instance, n->name, n->name, NULL);
    if (!b->exit) {
        Scope *exit = allocate(sizeof(Scope));
        *exit = (Scope){.module = b->handler->module, .token = b->slot, .exit = b, .index = -1};
        b->exit = exit;
    }
    *saved = (HandlerExit){s->context, s->path, b};
    ContextPath *path = allocate(sizeof(ContextPath));
    *path = (ContextPath){b->exit, s->path};
    s->context = bind_scope(s->program, s->context, b->exit);
    s->path = path;
    return arm->function;
}

void depend_on_handlers(Check *s) {
    if (!s->program->contexts) return;
    for (Module *m = s->program->modules; m; m = m->next)
        for (Record *r = m->records; r; r = r->next)
            for (HandlerArm *arm = r->arms; arm; arm = arm->next) {
                ContextUse *u = use(s);
                u->slot = HANDLER_SLOT;
                u->operation = arm->operation;
                u->binding = handler_choice(s->context, arm->operation);
            }
}

void enter_handler_binding(Check *s, Binding *b, Token *operation, HandlerExit *saved) {
    if (s->program->contexts) {
        ContextUse *u = use(s);
        u->slot = HANDLER_SLOT;
        u->operation = operation;
        u->binding = b;
    }
    if (!b->exit) {
        Scope *exit = allocate(sizeof(Scope));
        *exit = (Scope){.module = b->handler->module, .token = b->slot, .exit = b, .index = -1};
        b->exit = exit;
    }
    *saved = (HandlerExit){s->context, s->path, b};
    ContextPath *path = allocate(sizeof(ContextPath));
    *path = (ContextPath){b->exit, s->path};
    s->context = bind_scope(s->program, s->context, b->exit);
    s->path = path;
}

void leave_handler_arm(Check *s, HandlerExit saved) {
    s->context = saved.context;
    s->path = saved.path;
}

unsigned sim_threads(Instance *i) {
    Binding *b = selected(i->context, SCHED_SLOT);
    return b ? b->simulated_threads : 0;
}

bool sim_atomics(Instance *i) {
    Binding *b = selected(i->context, SCHED_SLOT);
    return b && b->interleave_atomics;
}

static Binding *installed(Context *c, Scope *site) {
    Binding *b = selected(c, ALLOC_SLOT);
    if (!b || !b->region) return NULL;
    if (b->target == site) return b;
    for (Binding *local = site->bindings; local; local = local->next)
        if (b == local && !local->target) return local;
    return NULL;
}

static void allocator_mode(Check *s, Binding *b) {
    if (!b || !b->threaded) return;
    Token *prior = s->instance->allocator_mode;
    if (prior && !is(prior, b->threaded->text)) error(b->threaded, "conflicting lwmalloc threading settings");
    s->instance->allocator_mode = b->threaded;
}

Binding *context_binding(Check *s, unsigned slot) {
    if (!s->program->contexts) return NULL;
    Binding *b = selected(s->context, slot);
    if (slot == ALLOC_SLOT) allocator_mode(s, b);
    ContextUse *u = use(s);
    u->slot = slot;
    u->binding = b;
    return b;
}

static Context *replay(Program *p, Context *c, ContextPath *path) {
    if (!path) return c;
    return bind_scope(p, replay(p, c, path->outer), path->scope);
}

typedef struct MatchPath {
    Instance *instance;
    Context *context;
    struct MatchPath *parent;
} MatchPath;

static bool same_binding(Binding *x, Binding *y) {
    if (x && ((x->kind == ALLOC_SLOT && !x->region && !x->threaded) || (x->kind == IO_SLOT && !x->source))) x = NULL;
    if (y && ((y->kind == ALLOC_SLOT && !y->region && !y->threaded) || (y->kind == IO_SLOT && !y->source))) y = NULL;
    if (x == y) return true;
    if (!x || !y || x->kind != y->kind) return false;
    if (x->kind == RANDOM_SLOT) return x->provider == y->provider;
    if (x->kind == IO_SLOT) return x->source == y->source;
    if (x->kind == ALLOC_SLOT) {
        if (x->threaded || y->threaded) return x->threaded && y->threaded && is(x->threaded, y->threaded->text);
        if (x->region == SCOPE_NODE || y->region == SCOPE_NODE) return false;
        return x->region == y->region && x->capacity == y->capacity;
    }
    if (x->kind == BUDGET_SLOT) return true;
    if (x->kind == CPU_SLOT) return x->cpu == y->cpu;
    if (x->kind == HANDLER_SLOT) return x->handler == y->handler;
    return false;
}

static bool same_view_context(Context *left, Context *right) {
    if (left == right) return true;
    Context empty = {0};
    if (!left) left = &empty;
    if (!right) right = &empty;
    if (left->mocks != right->mocks) return false;
    for (unsigned j = 0; j < SLOT_COUNT; ++j) {
        if (j == AUTHORITY_SLOT) continue;
        if (!same_binding(left->slots[j], right->slots[j]) ||
            !same_binding(left->pinned[j], right->pinned[j])) return false;
    }
    Rule *a = left->qualified, *b = right->qualified;
    while (a && b) {
        if (a->binding->target != b->binding->target || !same_binding(a->binding, b->binding)) return false;
        a = a->next;
        b = b->next;
    }
    if (a || b) return false;
    for (a = left->handlers, b = right->handlers; a && b; a = a->next, b = b->next)
        if (!same_binding(a->binding, b->binding)) return false;
    return !a && !b;
}

static bool matches(Program *p, Instance *i, Context *c, MatchPath *path, unsigned *work, unsigned depth) {
    if (i->context == c) return true;
    if (i->active || depth > MAX_DEPTH || ++*work > 50000) return false;
    for (MatchPath *at = path; at; at = at->parent)
        if (at->instance == i && at->context == c) return true;
    MatchPath step = {i, c, path};
    for (ContextUse *u = i->uses; u; u = u->next) {
        Context *alt = replay(p, c, u->path);
        if (u->table) {
            if (!same_view_context(alt, u->entered)) return false;
        } else if (!u->callee) {
            Binding *choice = u->installation ? installed(alt, u->installation) :
                              u->slot == HANDLER_SLOT ? handler_choice(alt, u->operation) : selected(alt, u->slot);
            if (!same_binding(choice, u->binding)) return false;
        } else {
            Function *f = resolved(alt, u->original);
            if (f != u->callee->function) return false;
            if (!matches(p, u->callee, function_context(p, f, alt), &step, work, depth + 1)) return false;
        }
    }
    return true;
}

bool context_matches(Program *p, Instance *i, Context *context) {
    unsigned work = 0;
    return matches(p, i, context, NULL, &work, 0);
}

static Ref fresh_credit(Check *s, Node *fuel) {
    Token *t = fuel->token;
    Ref units = value(s, fuel->b->a, I64);
    if (units.known && units.bits > INT64_MAX) error(t, "fuel cannot be negative");
    int dst = slots(s, t, 1);
    emit(s, t, COPY, dst, units.slot, 0, I64);
    return reference(dst, I64);
}

bool work_allowance_constructor(Module *module, Node *expr) {
    if (!constructor(expr, "Fuel") && !constructor(expr, "Budget")) return false;
    Token *name = expr->a->token;
    return !find_record(module, name) && !lookup_provider(module, name);
}

bool bind_fuel(Check *s, Node *n) {
    Node *expr = n->b;
    if (!work_allowance_constructor(s->module, expr)) return false;
    Token *name = n->a->token;
    if (n->a->kind != IDENT || is(name, "_") || n->type || n->mode == 2 || lookup(s, name, false))
        error(name, "fuel needs a new immutable binding");
    if (!n->mode && binding_function(s)->explicit_locals)
        error(name, "implicit declaration of '%s', use let", name->text);
    Node *fuel = work_allowance_input(expr);
    if (fuel->kind == IDENT) error(fuel->token, "cannot copy a work allowance");
    Ref credit = fresh_credit(s, fuel);
    declare(s, name, credit, true)->fuel = true;
    emit(s, name, WRITE_BINDING, credit.slot, 0, 0, 0);
    return true;
}

static void open_guard(Check *s, Token *t, Guard *guard) {
    guard->loop = s->loop;
    guard->outer = s->guards;
    s->guards = guard;
    if (!s->handler) return;
    guard->checkpoint = slots(s, t, 1);
    emit(s, t, SAVE_DUTIES, guard->checkpoint, 0, 0, 0)->group = guard->group;
}

static void watch_guard(Check *s, Guard *guard) {
    guard->handler = s->handler;
    guard->handled = s->handled;
    if (!s->handler) return;
    guard->failed = label();
    s->handler = guard->failed;
}

static unsigned guard_reasons(unsigned kind) {
    unsigned reasons = 1u << (kind == SCOPE_FUEL ? E_BUDGET : kind == SCOPE_AUTHORITY ? E_DENIED : E_MEMORY);
    return placed_scope(kind) ? reasons | (1u << E_DENIED) : reasons;
}

/* The scheduler that scope itself installs, given the context of its body. */
Binding *scope_scheduler(Context *inside, Scope *scope) {
    Binding *b = selected(inside, SCHED_SLOT);
    Binding *local = b && scope ? scope->bindings : NULL;
    while (local && local != b && !(b->simulated_threads && local->kind == SCHED_SLOT && !local->target))
        local = local->next;
    return local ? b : NULL;
}

/* What entering scope can fail with, given the context of its body. */
unsigned scope_reasons(Context *inside, Scope *scope) {
    unsigned reasons = scope_scheduler(inside, scope) ? (1u << E_MEMORY) | (1u << E_DENIED) : 0;
    Binding *region = NULL;
    for (Binding *b = scope->bindings; b; b = b->next) {
        if (b->kind == AUTHORITY_SLOT) reasons |= guard_reasons(SCOPE_AUTHORITY);
        if (b->kind == BUDGET_SLOT) reasons |= guard_reasons(SCOPE_FUEL);
        if (b->kind == ALLOC_SLOT && !b->target) region = installed(inside, scope);
    }
    return region ? reasons | guard_reasons(region->region) : reasons;
}

/* What a call to f can fail with before its body starts. */
unsigned entry_reasons(Program *p, Function *f, Context *context, bool known) {
    unsigned reasons = f->module->defaults ? scope_reasons(context, f->module->defaults) : 0;
    bool charged = p->contexts && p->contexts->budget && (!known || selected(context, BUDGET_SLOT));
    return charged ? reasons | guard_reasons(SCOPE_FUEL) : reasons;
}

/* A task run by another thread hands over the heap its result lives in. */
unsigned await_reasons(Context *context) {
    Binding *b = selected(context, SCHED_SLOT);
    return b && !b->simulated_threads && b->expression->b ? 1u << E_MEMORY : 0;
}

bool simulated_context(Context *context) {
    Binding *b = selected(context, SCHED_SLOT);
    return b && b->simulated_threads;
}

bool simulated_program(Program *p) {
    return p->contexts && p->contexts->simulated;
}

/* The function that answers here instead of the system. */
Function *slot_provider(Context *context, unsigned slot, Token *name) {
    Binding *b = selected(context, slot);
    if (slot != IO_SLOT) return b ? b->provider : NULL;
    return b && b->source ? resolve_public(b->source, name) : NULL;
}

bool slot_provided(Program *p, unsigned slot) {
    return p->contexts && (p->contexts->provided & (1u << slot));
}

static void enter_guard(Check *s, Token *t, unsigned kind, Ref arg, Variable *borrowed) {
    Guard *guard = allocate(sizeof(Guard));
    bool meta = kind == SCOPE_FUEL || kind == SCOPE_AUTHORITY;
    int node = slots(s, t, meta ? 2 : 1);
    *guard = (Guard){.kind = kind, .node = node, .boundary = s->instance->slots, .borrowed = borrowed};
    open_guard(s, t, guard);
    Instruction *op = emit(s, t, ENTER_SCOPE, node, arg.slot, meta ? node + 1 : 0, kind);
    if (kind == SCOPE_POOL || kind == SCOPE_ARENA) op->region_boundary = guard->boundary;
    op->reasons = guard_reasons(kind);
    fallible(s, op, ERROR);
    watch_guard(s, guard);
}

static void enter_restrictions(Check *s, Scope *scope) {
    if (!scope) return;
    for (Binding *b = scope->bindings; b; b = b->next) {
        if (b->kind == AUTHORITY_SLOT) {
            enter_guard(s, b->slot, SCOPE_AUTHORITY, authority(s, b->expression), NULL);
            continue;
        }
        if (b->kind != BUDGET_SLOT) continue;
        Node *fuel = work_allowance_input(b->expression);
        if (fuel->kind == IDENT) {
            Token *name = fuel->token;
            Variable *v = lookup(s, name, false);
            if (!v || !v->fuel) error(name, "budget needs a Fuel or Budget binding");
            if (v->borrowed) error(name, "work allowance '%s' is already active", name->text);
            v->used = v->borrowed = true;
            if (s->program->querying) query_reference(s->program, s->instance, name, v->name, v->ref.type);
            emit(s, name, READ_BINDING, 0, v->ref.slot, 0, 0);
            enter_guard(s, name, SCOPE_FUEL, v->ref, v);
        } else {
            enter_guard(s, b->slot, SCOPE_FUEL, fresh_credit(s, fuel), NULL);
        }
    }
}

static void install_allocator(Check *s, Scope *scope) {
    if (!scope) return;
    for (Binding *local = scope->bindings; local; local = local->next) {
        if (local->kind != ALLOC_SLOT || local->target) continue;
        ContextUse *u = use(s);
        u->installation = scope;
        allocator_mode(s, selected(s->context, ALLOC_SLOT));
        u->slot = ALLOC_SLOT;
        Binding *b = u->binding = installed(s->context, scope);
        if (!b) return;
        Ref setting;
        if (b->region == SCOPE_NODE) {
            setting = value(s, b->expression->b->a, I32);
            if (setting.known && setting.bits >= NUMA_NODES)
                error(b->slot, "memory node must be between 0 and %u", NUMA_NODES - 1);
        } else setting = constant(s, local->slot, I64, b->capacity);
        enter_guard(s, local->slot, b->region, setting, NULL);
        return;
    }
}

static bool contains_storage(Type type) {
    if (owned_type(type)) return true;
    Record *r = record(type);
    if (!r) return false;
    if (r->view_of) return true;
    for (int j = 0; j < r->slots; ++j)
        if (owned_type(r->flat[j]) || r->flat[j] == UNION_SLOT) return true;
    return false;
}

static bool region_guard(Guard *g) {
    return g->kind == SCOPE_ARENA || g->kind == SCOPE_POOL;
}

int region_owner(Check *s) {
    for (Guard *g = s->guards; g; g = g->outer)
        if (region_guard(g)) return g->node;
    return 0;
}

int region_boundary(Check *s) {
    for (Guard *g = s->guards; g; g = g->outer)
        if (region_guard(g)) return g->boundary;
    return 0;
}

void check_region_write(Check *s, Token *site, Type type, int slot) {
    if (!contains_storage(type)) return;
    if (slot < region_boundary(s)) error(site, "scoped allocator storage may escape through an outer binding");
}

void check_escape(Check *s, Token *site, Type type, int slot) {
    if (!contains_storage(type)) return;
    for (Guard *g = s->guards; g; g = g->outer) {
        if (!region_guard(g) || slot < g->boundary) continue;
        if (sequence(type)) {
            bool safe = false;
            for (Instruction *op = s->instance->first; op; op = op->next) {
                if (op->dst != slot || op->op >= READ_BINDING) continue;
                safe = op->op == TEXT || op->op == TEXT16 ||
                       ((op->op == COPY || op->op == VIEW || op->op == SUBSTRING) &&
                                           op->a < g->boundary);
                if (!safe) break;
            }
            if (safe) continue;
        }
        error(site, "value or view cannot outlive its scoped allocator");
    }
}

bool metered(Check *s) {
    return selected(s->context, BUDGET_SLOT) != NULL;
}

void charge_work(Check *s, Token *t) {
    if (!metered(s)) return;
    Instruction *op = emit(s, t, CHARGE_WORK, 0, 0, 0, 0);
    op->reasons = 1u << E_BUDGET;
    fallible(s, op, ERROR);
}

static Ref scheduler_count(Check *s, Scope *scope) {
    if (scope) {
        for (Binding *b = scope->bindings; b; b = b->next) {
            if (b->kind != SCHED_SLOT || b->simulated_threads || !b->expression->b) continue;
            return value(s, b->expression->b->a, I32);
        }
    }
    return (Ref){0};
}

static void install_scheduler(Check *s, Scope *scope, Ref count) {
    Binding *b = scope_scheduler(s->context, scope);
    if (!b) return;
    Binding *local = scope->bindings;
    while (local && local != b && !(b->simulated_threads && local->kind == SCHED_SLOT && !local->target))
        local = local->next;
    if (!local) return;
    Token *site = local->slot;
    if (s->program->library) unsupported(site, "scheduler in a C library");
    if (restricted_task(s))
        error(site, "a scheduler cannot cross a scoped allocator, authority or work budget");
    if (!count.type) count = constant(s, site, I32, local->simulated_threads ? local->simulated_threads : 1);
    if (count.known && (!count.bits || count.bits > THREAD_CORES))
        error(site, "scheduler threads must be between 1 and %u", THREAD_CORES);
    int slot = slots(s, site, 2);
    Guard *guard = allocate(sizeof(Guard));
    ThreadGroup *group = allocate(sizeof(ThreadGroup));
    group->needed = &b->runtime;
    *guard = (Guard){.kind = SCOPE_SCHEDULER, .node = slot, .group = group};
    open_guard(s, site, guard);
    unsigned stack = b->simulated_threads || (count.known && count.bits == 1) ? 0 : MAX_STACK;
    s->program->has_tasks = true;
    b->concurrent |= stack != 0;
    b->runtime |= stack != 0;
    Instruction *op = emit(s, site, SCHED_OPEN, slot, count.slot, slot + 1, stack);
    op->group = group;
    if (local->simulated_threads) {
        op->trial = allocate(sizeof(TrialSite));
        *op->trial = (TrialSite){.name = s->instance->function->name, .owner = s->instance, .type = U64,
                                 .action = DRAW_SCHEDULE, .dynamic = true};
    }
    op->reasons = (1u << E_MEMORY) | (1u << E_DENIED);
    fallible(s, op, ERROR);
    watch_guard(s, guard);
}

void enter_context(Check *s) {
    narrow_cpu(s);
    enter_restrictions(s, s->module->defaults);
    Function *f = s->instance->function;
    if (f->test && f->constraint) install_allocator(s, f->constraint->settings);
    install_allocator(s, s->module->defaults);
    if (f->test && f->constraint && selected(s->context, SCHED_SLOT)) {
        Context *saved = s->context;
        Context outer = *saved;
        outer.slots[SCHED_SLOT] = NULL;
        s->context = intern_context(s->program->contexts, &outer);
        Ref count = scheduler_count(s, f->constraint->settings);
        s->context = saved;
        install_scheduler(s, f->constraint->settings, count);
    }
    if (s->program->contexts->budget && context_binding(s, BUDGET_SLOT))
        charge_work(s, s->instance->function->name);
}

ThreadGroup *task_owner(Check *s) {
    if (!selected(s->context, SCHED_SLOT)) return NULL;
    for (Guard *g = s->guards; g; g = g->outer)
        if (g->kind == SCOPE_SCHEDULER) return g->group;
    return inherited_tasks(s->instance);
}

bool local_scheduler(Check *s) {
    for (Guard *g = s->guards; g; g = g->outer)
        if (g->kind == SCOPE_SCHEDULER) return true;
    return false;
}

bool restricted_thread(Check *s) {
    for (Guard *g = s->guards; g; g = g->outer)
        if (!g->group && !placed_scope(g->kind)) return true;
    return false;
}

bool restricted_task(Check *s) {
    for (Guard *g = s->guards; g; g = g->outer)
        if (!g->group && !placed_scope(g->kind) && g->kind != SCOPE_FUEL) return true;
    return false;
}

static void exit_guard(Check *s, Token *site, Guard *g) {
    if (!g->group) {
        emit(s, site, EXIT_SCOPE, g->node, 0, 0, g->kind);
        return;
    }
    Label *handler = s->handler;
    unsigned handled = s->handled;
    s->handler = g->failed;
    s->handled = g->handled;
    Opcode close = g->kind == SCOPE_SCHEDULER ? SCHED_CLOSE : GROUP_EXIT;
    Instruction *op = emit(s, site, close, g->node, g->node + 1, 0, 0);
    op->group = g->group;
    fallible(s, op, 0);
    s->handler = handler;
    s->handled = handled;
}

static void close_guard(Check *s, Token *site, Guard *g, bool exits) {
    if (!exits) exit_guard(s, site, g);
    s->guards = g->outer;
    if (!g->failed) return;
    s->handler = g->handler;
    s->handled = g->handled;
    Label *done = exits ? NULL : label();
    if (done) jump(s, site, JUMP, 0, done);
    bind_label(s, g->failed);
    int scope = g->group ? g->node : 0;
    emit(s, site, UNWIND_DUTIES, g->checkpoint, scope, scope ? scope + 1 : 0, 0)->group = g->group;
    jump(s, site, PROPAGATE, 0, g->handler);
    if (done) bind_label(s, done);
}

bool hold_thread(Check *s, Token *site, Ref handle) {
    Guard *guard = s->guards;
    while (guard && (placed_scope(guard->kind) || guard->kind == SCOPE_SCHEDULER)) guard = guard->outer;
    Record *record_type = record(handle.type);
    if (!guard || !guard->group || !record_type || !record_type->worker) return false;
    move_resource(s, site, handle);
    emit(s, site, GROUP_ADD, guard->node, handle.slot, 0, 0)->group = guard->group;
    add_worker(guard->group, record_type->worker);
    return true;
}

void add_worker(ThreadGroup *group, Instance *worker) {
    for (unsigned j = 0; j < group->count; ++j)
        if (group->entries[j] == worker) return;
    if (group->count == group->capacity) {
        unsigned capacity = group->capacity ? group->capacity * 2 : 4;
        size_t bytes = group->count * sizeof(Instance *);
        group->entries = resize_array(group->entries, bytes, bytes, capacity * sizeof(Instance *));
        group->capacity = capacity;
    }
    group->entries[group->count++] = worker;
}

bool thread_scope(Check *s, Node *n) {
    context_binding(s, SCHED_SLOT);
    if (restricted_thread(s)) error(n->token, "thread.scope requires unrestricted thread creation");
    ThreadGroup *group = allocate(sizeof(ThreadGroup));
    int slot = slots(s, n->token, 2);
    Guard guard = {.node = slot, .group = group};
    Instance *fn = s->instance;
    Instruction *before = fn->last;
    open_guard(s, n->token, &guard);
    Instruction *start = emit(s, n->token, GROUP_ENTER, slot, slot + 1, 0, 0);
    start->group = group;
    watch_guard(s, &guard);
    bool exits = statement(s, n->a);
    close_guard(s, n->token, &guard, exits);
    Instruction **link = before ? &before->next : &fn->first;
    fn->last = before;
    while (*link) {
        Instruction *op = *link;
        if ((op->op == GROUP_ENTER || op->op == GROUP_EXIT || duty_checkpoint(op)) && op->group == group) {
            if (!group->count) {
                *link = op->next;
                continue;
            }
            if (op->op == GROUP_EXIT) {
                op->reasons = (1u << E_PANICKED) | (1u << E_MEMORY);
                fn->reason_mask |= op->reasons & ~op->handled;
            }
        }
        fn->last = op;
        link = &op->next;
    }
    return exits;
}

void leave_guards(Check *s, Token *t, Guard *stop) {
    for (Guard *g = s->guards; g && g != stop; g = g->outer) exit_guard(s, t, g);
}

void leave_context(Check *s, Token *t, bool loop) {
    for (Guard *g = s->guards; g && (!loop || g->loop == s->loop); g = g->outer)
        exit_guard(s, t, g);
}

Scope *context_scope(Program *p, Node *n) {
    return p->contexts->scopes[n->mode];
}

bool stateful_handler(Check *s) {
    for (Rule *r = s->context ? s->context->handlers : NULL; r; r = r->next)
        if (r->binding->handler->handler_state || r->binding->handler->continuation_cells) return true;
    return false;
}

static void install_handler_state(Check *s, Scope *scope) {
    for (Binding *b = scope->bindings; b; b = b->next) {
        if (b->kind != HANDLER_SLOT) continue;
        Record *r = b->handler;
        if (!r->handler_state && !r->continuation_cells) {
            if (b->expression->b) error(b->expression->token, "a handler without fields takes no arguments");
            continue;
        }
        if (b->scope || scope->test) unsupported(b->slot, "overriding a handler that has state");
        for (Rule *q = s->context ? s->context->qualified : NULL; q; q = q->next)
            if (q->binding->kind == HANDLER_SLOT && is(q->binding->slot, b->slot->text))
                unsupported(b->slot, "overriding a handler that has state");
        for (Rule *pin = s->context ? s->context->handlers : NULL; pin; pin = pin->next)
            if (pin->pinned && is(pin->binding->slot, b->slot->text))
                unsupported(b->slot, "overriding a handler that has state");
        for (Rule *active = s->context ? s->context->handlers : NULL; active; active = active->next)
            if (active->binding->handler == r)
                unsupported(b->slot, "a stateful handler installed inside another instance of itself");
        Ref object = value(s, b->expression, r->type);
        if (object.type != r->type) error(b->expression->token, "expected a %s handler", r->name->text);
        for (int j = 0; j < r->count; ++j) {
            if (continuation_type(s->program, r->fields[j].type)) continuation_reset(s, b->slot, r, j);
            else if (s->program->continuation_queue && r->fields[j].type == s->program->continuation_queue->type)
                continuation_queue_reset(s, b->slot, r, j);
            else store_handler_state(s, b->slot, r->handler_state[j], field_ref(object, r->fields[j]));
        }
    }
}

bool apply_context(Check *s, Node *n) {
    Scope *scope = context_scope(s->program, n);
    if (s->yielding || s->resumable) {
        for (Binding *b = scope->bindings; b; b = b->next) {
            if (b->kind != HANDLER_SLOT || b->handler->handler_state)
                unsupported(b->slot, "an apply inside a generator other than of handlers without state");
        }
    }
    Context *saved = s->context;
    Guard *outer = s->guards;
    install_handler_state(s, scope);
    Ref count = scheduler_count(s, scope);
    enter_restrictions(s, scope);
    ContextPath *path = allocate(sizeof(ContextPath));
    *path = (ContextPath){scope, s->path};
    s->context = bind_scope(s->program, saved, scope);
    s->path = path;
    for (Binding *b = scope->bindings; b; b = b->next) {
        if (b->kind != HANDLER_SLOT) continue;
        if (!b->inner) b->inner = s->context;
        unsigned j = 0;
        while (j < b->inner_count && b->inners[j] != s->context) ++j;
        if (j == b->inner_count) {
            if (j == 64 && b->handler->continuation_cells)
                unsupported(b->slot, "a handler whose arms keep their continuation, installed under more than 64 contexts");
            if (j < 64) b->inners[b->inner_count++] = s->context;
        }
    }
    uint8_t profile = s->profile, ceiling = s->ceiling;
    narrow_cpu(s);
    install_allocator(s, scope);
    install_scheduler(s, scope, count);
    Label *aborted = NULL;
    Binding *kept[16];
    unsigned keeping = 0;
    for (Binding *b = scope->bindings; b; b = b->next) {
        if (b->kind != HANDLER_SLOT) continue;
        bool abortive = false;
        for (HandlerArm *arm = b->handler->arms; arm; arm = arm->next) abortive |= arm->function->abortive;
        if (!abortive) continue;
        if (keeping == 16) unsupported(b->slot, "this many handlers whose arms may not resume in one apply");
        if (!aborted) aborted = label();
        kept[keeping++] = b;
        b->abort = aborted;
        b->abort_instance = s->instance;
        b->abort_guards = s->guards;
        b->abort_vars = s->vars;
    }
    bool exits = statement(s, n->a);
    if (aborted) {
        bind_label(s, aborted);
        exits = false;
        for (unsigned j = 0; j < keeping; ++j) kept[j]->abort = NULL;
    }
    while (s->guards != outer) {
        Guard *g = s->guards;
        close_guard(s, n->token, g, exits);
        if (g->borrowed) g->borrowed->borrowed = false;
    }
    s->context = saved;
    s->profile = profile;
    s->ceiling = ceiling;
    s->path = path->outer;
    return exits;
}

static void describe(Buffer *out, Binding *b, const char *prefix, ContextPosition position, void *data) {
    if (!b) return;
    if (b->kind == SCHED_SLOT) {
        if (b->simulated_threads) {
            const char *entry = format("%s%ssched=Sim(threads=%u%s)", out->size ? "," : "", prefix,
                                       b->simulated_threads, b->interleave_atomics ? ",interleave=atomics" : "");
            append(out, entry, strlen(entry));
            return;
        }
        const char *entry = format("%s%ssched=Scheduler@%u:%u", out->size ? "," : "", prefix,
                                   b->slot->line, b->slot->column);
        append(out, entry, strlen(entry));
        return;
    }
    if (b->kind == CPU_SLOT) {
        const char *entry = format("%s%scpu=limit(v%u)", out->size ? "," : "", prefix, b->cpu);
        append(out, entry, strlen(entry));
        return;
    }
    if (b->kind == BUDGET_SLOT) {
        if (out->size) append(out, ",", 1);
        append(out, "budget=Fuel", 11);
        return;
    }
    if (b->kind == ALLOC_SLOT && b->threaded) {
        const char *entry = format("%s%salloc=lwmalloc(threaded=%s)", out->size ? "," : "", prefix,
                                   b->threaded->text);
        append(out, entry, strlen(entry));
        return;
    }
    if (b->kind == ALLOC_SLOT && b->region) {
        const char *allocator;
        if (b->region == SCOPE_NODE) allocator = format("alloc.on(%s)", b->expression->b->a->token->text);
        else if (b->region == SCOPE_INTERLEAVE) allocator = "alloc.interleaved()";
        else allocator = b->region == SCOPE_ARENA ? "arena" : format("pool(%u)", b->capacity);
        const char *entry = format("%s%salloc=%s", out->size ? "," : "", prefix, allocator);
        append(out, entry, strlen(entry));
        return;
    }
    Token *site = b->provider ? b->provider->name : b->handler ? b->handler->name : b->expression->token;
    const char *entry;
    if (position) {
        entry = format("%s%s%s=%s", out->size ? "," : "", prefix, b->slot->text, position(data, b, site));
    } else {
        const char *path = strrchr(site->source->path, '/');
        entry = format("%s%s%s=%s@%s:%u:%u", out->size ? "," : "", prefix, b->slot->text,
                       site->text, path ? path + 1 : site->source->path, site->line, site->column);
    }
    append(out, entry, strlen(entry));
}

void context_bounds(Instance *i) {
    const char *key = context_key(i);
    if (*key) printf("  providers: %s\n", key);
    for (ContextUse *u = i->uses; u; u = u->next) {
        if (!u->installation || !u->binding) continue;
        if (u->binding->region == SCOPE_POOL)
            printf("  fixed pool: %u bytes at line %u, guarded by OutOfMemory\n",
                   u->binding->capacity, u->installation->token->line);
        else printf("  arena: retained until scope exit at line %u\n", u->installation->token->line);
    }
}

static bool required(Requirement *head, Binding *b, Function *mock) {
    for (Requirement *r = head; r; r = r->next)
        if (r->binding == b && r->mock == mock) return true;
    return false;
}

static bool require(Instance *i, Binding *b, Function *mock, Token *operation) {
    if (!mock) {
        if (same_binding(b, NULL)) return false;
        if (b->kind == HANDLER_SLOT) {
            if (handler_choice(i->context, operation) != b) return false;
        } else if (selected(i->context, b->kind) != b &&
                   (!b->target || qualified(i->context, b->target, b->kind) != b)) return false;
    }
    Requirement **head = &i->uses->requirements;
    if (required(*head, b, mock)) return false;
    Requirement *r = allocate(sizeof(Requirement));
    *r = (Requirement){b, mock, *head, operation};
    *head = r;
    return true;
}

bool update_requirements(Instance *i) {
    if (!i->context) return false;
    bool changed = false;
    for (ContextUse *u = i->uses; u; u = u->next) {
        if (!u->callee) {
            changed |= require(i, u->binding, NULL, u->operation);
            continue;
        }
        Instance *target = u->callee;
        if (target->function != u->original) changed |= require(i, NULL, target->function, NULL);
        if (!target->uses || !u->entered) continue;
        for (Requirement *r = target->uses->requirements; r; r = r->next) {
            Binding *b = r->binding;
            if (b && b->kind == HANDLER_SLOT) b = handler_choice(u->entered, r->operation);
            else if (b) {
                if (b == selected(target->context, b->kind)) b = selected(u->entered, b->kind);
                else b = qualified(u->entered, b->target, b->kind);
            }
            changed |= require(i, b, r->mock, r->operation);
        }
    }
    return changed;
}

void check_worker_context(Instance *i, Token *site) {
    if (!i->uses) return;
    for (Requirement *r = i->uses->requirements; r; r = r->next)
        if (r->binding && r->binding->kind == SCHED_SLOT && !r->binding->simulated_threads)
            error(site, "an OS worker cannot inherit a scheduler, install one inside the worker");
}

static const char *render_context(Context *c, Requirement *head, bool all, ContextPosition position, void *data) {
    if (!c || (!head && !all)) return "";
    Buffer out = {0};
    for (unsigned j = 0; j < SLOT_COUNT; ++j) {
        Binding *b = c->slots[j];
        if (b && (all || required(head, b, NULL)))
            describe(&out, b, c->pinned[j] == b ? "*." : "", position, data);
    }
    for (Rule *r = c->handlers; r; r = r->next)
        if (all || required(head, r->binding, NULL)) describe(&out, r->binding, "", position, data);
    for (Rule *r = c->qualified; r; r = r->next) {
        Binding *b = r->binding;
        if (b != c->slots[b->kind] && (all || required(head, b, NULL)))
            describe(&out, b, format("%s.", b->target->name->text), position, data);
    }
    for (Mock *m = c->mocks; m; m = m->next) {
        if (!all && !required(head, NULL, m->replacement)) continue;
        Token *site = m->replacement->name;
        char *entry = position ? format("%smock.%s", out.size ? "," : "", position(data, NULL, site)) :
                                 format("%smock.%s@%u:%u", out.size ? "," : "", site->text, site->line, site->column);
        append(&out, entry, strlen(entry));
    }
    append(&out, "", 1);
    return (const char *)out.data;
}

const char *context_key(Instance *i) {
    return context_label(i, NULL, NULL);
}

const char *context_label(Instance *i, ContextPosition position, void *data) {
    const char *key = render_context(i->context, i->uses ? i->uses->requirements : NULL, false, position, data);
    if (!i->profile) return key;
    return format("%s%starget=%s%s", key, *key ? "," : "", profile_text(i->profile),
                  i->profile & PROFILE_GUARDED ? "" : ",static");
}

void enforce_instances(Function *f, Type *args, Context *context, unsigned count) {
    unsigned limit = f->constraint ? f->constraint->limit : 64;
    if (count <= limit) return;
    Buffer types = {0};
    for (int j = 0; j < f->count; ++j) {
        const char *type = type_string(args[j]);
        if (j) append(&types, ", ", 2);
        append(&types, type, strlen(type));
    }
    append(&types, "", 1);
    error(f->name, "'%s' needs at least %u instances, limit %u, latest types (%s), overrides [%s], use instances(%u)",
          f->name->text, count, limit, (const char *)types.data, render_context(context, NULL, true, NULL, NULL), count);
}
