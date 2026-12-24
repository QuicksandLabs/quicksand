#include "pointers.h"
#include "context.h"
#include <string.h>

bool derives(Record *actual, Record *base) {
    for (Record *r = actual; r; r = r->base)
        if (r == base) return true;
    return false;
}

bool outcome_matches(Type pattern, Type payload) {
    if (pattern == payload) return true;
    return pattern >= 256 && payload >= 256 && record(pattern) && derives(record(payload), record(pattern));
}

Record *view_root(Record *r) {
    Record *base = r;
    for (Record *at = r->base; at; at = at->base)
        if (at->dynamic) base = at;
    return base;
}

Function *find_method(Record *r, Token *name) {
    for (Record *at = r; at && at->module; at = at->base) {
        Function *f = declared_method(at, name);
        if (f) return f;
    }
    return NULL;
}

Type view_type(Record *r) {
    if (!r->view) {
        Record *view = new_record(NULL, r->name);
        view->view_of = r;
        view->defined = true;
        view->alignment = 8;
        view->bytes = 16;
        view->slots = 1;
        view->flat = allocate(sizeof(Type));
        view->flat[0] = view->type;
        r->view = view;
    }
    return r->view->type;
}

static void inherit(Record *r, unsigned depth) {
    if (!r->base || r->inherited) return;
    if (r->active) error(r->name, "cyclic inheritance");
    if (depth >= MAX_DEPTH) error(r->name, "inheritance chain too deep");
    r->active = true;
    Record *base = r->base;
    base->has_subclass = true;
    if (r->plain || base->plain) error(r->name, "structs do not support inheritance");
    if (base->destroyers || r->destroyers) unsupported(r->name, "linear inheritance");
    if (base->tag_type) error(r->name, "cannot extend a tagged union");
    inherit(base, depth + 1);
    if (base->count + r->count > MAX_ARGS) error(r->name, "too many inherited fields");
    for (int i = 0; i < r->count; ++i) {
        Token *field = r->fields[i].name;
        for (int j = 0; j < base->count; ++j)
            if (is(field, base->fields[j].name->text)) error(field, "duplicate inherited field");
    }
    memmove(r->fields + base->count, r->fields, (size_t)r->count * sizeof(Field));
    memcpy(r->fields, base->fields, (size_t)base->count * sizeof(Field));
    r->count += base->count;
    r->inherited = true;
    r->active = false;
}

static void compatible(Function *f, Function *base) {
    if (f->scheme || base->scheme) unsupported(f->name, "dynamic methods with generic parameters");
    if (f->count != base->count) error(f->name, "override parameter count does not match");
    for (int j = 1; j < f->count; ++j) {
        Param a = f->params[j], b = base->params[j];
        if (a.type != b.type || a.copy != b.copy || a.rest != b.rest || a.shape != b.shape ||
            a.text_access > b.text_access || !is(a.name, b.name->text))
            error(a.name, "override must match parameter '%s' and its type", b.name->text);
    }
    if (f->result && base->result && f->result != base->result)
        error(f->name, "override result does not match the declared method");
    if (f->result_access < base->result_access)
        error(f->name, "override weakens the declared result access");
    if (base->result && (f->outcomes & ~base->outcomes))
        error(f->name, "override widens declared failure alternatives");
    if (f->contracts || base->contracts) unsupported(f->name, "overriding a method with contracts");
}

void prepare_records(Program *program) {
    for (Module *m = program->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            inherit(r, 0);
            validate_properties(r);
            if (r->constructor || r->invariants) {
                r->self = allocate(sizeof(Token));
                *r->self = *r->name;
                r->self->text = "this";
                r->self->length = 4;
            }
        }
    }
    for (Module *m = program->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            if (!f->receiver || operator_function(f) || updates_receiver(f)) continue;
            for (Record *r = f->receiver->base; r; r = r->base) {
                if (!r->dynamic) continue;
                Function *base = find_method(r, f->name);
                if (!base || private_name(base->name)) continue;
                if (accessor(f) != accessor(base)) error(f->name, "override changes a property into a method");
                if (private_name(f->name)) error(f->name, "a public dynamic method cannot become private");
                compatible(f, base);
            }
        }
    }
}

Ref dynamic_receiver(Check *s, Variable *v) {
    if (!v) return (Ref){0};
    Record *r = record(v->ref.type);
    if (r && r->view_of) return v->ref;
    if (s->virtual_self && v->parameter && is(v->name, "this"))
        return reference(s->virtual_self, s->instance->args[0]);
    return (Ref){0};
}

Receivers *view_owners(Check *s, Variable *v) {
    for (Loan *loan = s->loans; loan; loan = loan->next)
        if (loan->view == v) return loan->owners;
    return NULL;
}

void track_view(Check *s, Variable *v, Receivers *owners) {
    if (!owners) return;
    Loan *loan = allocate(sizeof(Loan));
    *loan = (Loan){v, owners, s->loans};
    s->loans = loan;
}

Variable *named_view_list(Check *s, Node *node) {
    if (!s->program->has_views || node->kind != IDENT) return NULL;
    Variable *v = lookup(s, node->token, false);
    return v && view_list(v->ref.type) ? v : NULL;
}

Ref read_view(Check *s, Node *node, Variable *list) {
    bool relative;
    Ref index = index_value(s, node->b, &relative);
    lookup(s, node->a->token, true);
    int dst = slots(s, node->token, 1);
    Instruction *read = emit(s, node->token, VIEW_AT, dst, list->ref.slot, index.slot, relative ? RELATIVE : 0);
    fallible(s, read, PANIC);
    return reference(dst, element(list->ref.type));
}

static Ref upcast(Token *site, Ref v, Type type) {
    Record *from = record(v.type & ~LIST)->view_of;
    Record *to = record(type & ~LIST)->view_of;
    if (!derives(from, to))
        error(site, "cannot convert %s to %s", type_string(v.type), type_string(type));
    return reference(v.slot, type);
}

static Receivers *pointed_owners(Check *s, Token *t, Ref input, Record *r) {
    int count = 1;
    for (unsigned j = 0; r->callable && j < r->borrow_count; ++j)
        for (Pointer *p = pointer_field(s, input, r->borrows + j).pointer; p; p = p->next) ++count;
    Receivers *owners = allocate(sizeof(Receivers) + (size_t)count * sizeof(Ref));
    owners->count = 1;
    for (unsigned j = 0; r->callable && j < r->borrow_count; ++j) {
        Pointer *p = pointer_field(s, input, r->borrows + j).pointer;
        if (!p) error(t, "cannot determine the lifetime of this safe pointer");
        for (; p; p = p->next) {
            if (p->element || p->node || !p->root)
                unsupported(t, "a function type for a lambda that captures a pointer into a collection");
            if (!(r->borrows[j].type & CONST_POINTER)) {
                p->root->changed = true;
                if (p->parameter) record_writes(s, p);
            }
            owners->items[owners->count] = p->root->ref;
            owners->items[owners->count++].pointer = p;
        }
    }
    return owners;
}

static Ref borrow_object(Check *s, Node *node, Type type, Receivers **keep, int dst, bool stored);

static Ref borrow_choice(Check *s, Node *node, Type type, Receivers **keep, int dst, bool stored) {
    Token *t = node->token;
    if (!dst) dst = slots(s, t, 1);
    Label *alternate = label(), *done = label();
    Receivers *roots[2] = {0};
    branch_condition(s, t, IF_FALSE, node->b, alternate, 0);
    Ref first = borrow_object(s, node->a, type, roots, dst, stored);
    if (first.slot != dst) emit(s, t, COPY, dst, first.slot, 0, type);
    jump(s, t, JUMP, 0, done);
    bind_label(s, alternate);
    Ref second = borrow_object(s, node->c, type, roots + 1, dst, stored);
    if (second.slot != dst) emit(s, t, COPY, dst, second.slot, 0, type);
    bind_label(s, done);
    *keep = merge_receivers(s, roots, 2);
    return reference(dst, type);
}

static Ref borrow_object(Check *s, Node *node, Type type, Receivers **keep, int dst, bool stored) {
    Token *t = node->token;
    Variable *v = NULL;
    Ref original = {0};
    bool callable = callable_view_rule(type) != NULL;
    if (callable && node->kind == CONDITIONAL) return borrow_choice(s, node, type, keep, dst, stored);
    if (node->kind == IDENT) {
        v = lookup(s, t, false);
        original = dynamic_receiver(s, v);
        if (original.type) lookup(s, t, true);
    } else if (node->kind == INDEX) {
        v = named_view_list(s, node->a);
        if (v) original = read_view(s, node, v);
    }
    if (original.type) {
        *keep = view_owners(s, v);
        return upcast(t, original, type);
    }
    if (stored && node->kind != IDENT && !callable) error(t, "a stored dynamic view needs a named receiver");
    Ref input = value(s, node, UNKNOWN);
    if (callable && callable_view_rule(input.type)) {
        *keep = NULL;
        return upcast(t, input, type);
    }
    Record *r = record(input.type);
    Record *base = record(type)->view_of;
    TypeRule *rule = base->interface;
    if (!r || (!rule && !derives(r, base)) || (input.type & TAINT))
        error(t, "cannot borrow %s as %s", type_string(input.type), type_string(type));
    if (r->callable && linear(input.type))
        error(t, "a lambda that holds a captured linear value can be called only once, so it cannot be stored as "
                 "a function value, call it or pass it as an argument");
    if (rule) add_receiver(s, rule, r, t);
    Receivers *owners = *keep = pointed_owners(s, t, input, r);
    owners->items[0] = v && v->owner ? v->owner->ref : input;
    Receivers *captured = s->loans ? captured_views(s, node, input) : NULL;
    if (captured) {
        Receivers *both[2] = {owners, captured};
        *keep = merge_receivers(s, both, 2);
    }
    if (!dst) dst = slots(s, t, 1);
    Instruction *borrow = emit(s, t, BORROW_VIEW, dst, input.slot, 0, input.type);
    borrow->receiver = r;
    borrow->contract = base;
    return reference(dst, type);
}

Receivers *merge_receivers(Check *s, Receivers **roots, int count) {
    if (count <= 1) return count ? roots[0] : NULL;
    unsigned char *seen = allocate(((size_t)s->instance->slots + 7) / 8);
    Receivers *owners = NULL;
    int capacity = 0;
    for (int j = 0; j < count; ++j) {
        Receivers *set = roots[j];
        if (!set || (j && set == roots[j - 1])) continue;
        for (int k = 0; k < set->count; ++k) {
            Ref owner = set->items[k];
            unsigned bit = 1u << (owner.slot % 8);
            if (seen[owner.slot / 8] & bit) continue;
            seen[owner.slot / 8] |= bit;
            if (!owners || owners->count == capacity) {
                size_t before = capacity ? sizeof(Receivers) + (size_t)capacity * sizeof(Ref) : 0;
                capacity = capacity ? capacity * 2 : count;
                size_t size = sizeof(Receivers) + (size_t)capacity * sizeof(Ref);
                owners = resize_array(owners, before, before, size);
                if (!before) owners->count = 0;
            }
            owners->items[owners->count++] = owner;
        }
    }
    return owners;
}

static Ref borrow_list(Check *s, Node *node, Type type, Receivers **keep, bool stored, int dst) {
    Token *t = node->token;
    Variable *v = named_view_list(s, node);
    if (v) {
        lookup(s, t, true);
        *keep = view_owners(s, v);
        return upcast(t, v->ref, type);
    }
    if (node->kind != ARRAY) error(t, "expected a list of borrowed dynamic views");
    int count = 0;
    for (Node *item = node->a; item; item = item->next) ++count;
    int first = count ? slots(s, t, count) : 0;
    int at = first;
    Receivers **roots = allocate((size_t)count * sizeof(Receivers *));
    for (Node *item = node->a; item; item = item->next, ++at) {
        Ref view = borrow_object(s, item, element(type), roots + (at - first), at, stored);
        if (view.slot != at) emit(s, item->token, COPY, at, view.slot, 0, view.type);
    }
    *keep = merge_receivers(s, roots, count);
    if (!dst) dst = slots(s, t, 1);
    Instruction *make = emit(s, t, VIEW_LIST, dst, first, 0, (unsigned)count);
    if (count) fallible(s, make, ERROR);
    return reference(dst, type);
}

Ref owned_function_view(Check *s, Token *site, Ref v, Type type) {
    Record *r = record(v.type);
    Record *base = record(type)->view_of;
    if (r->count) unsupported(r->callable->start, "returning or storing a function value that captures variables");
    add_receiver(s, base->interface, r, site);
    int dst = slots(s, site, 1);
    Instruction *borrow = emit(s, site, BORROW_VIEW, dst, v.slot, 0, v.type);
    borrow->receiver = r;
    borrow->contract = base;
    return reference(dst, type);
}

Type callable_view_source(Check *s, Node *node) {
    if (!s->program->has_views) return UNKNOWN;
    Type type = UNKNOWN;
    if (node->kind == IDENT) {
        Variable *v = lookup(s, node->token, false);
        if (v) type = v->ref.type;
    } else if (node->kind == INDEX) {
        Variable *list = named_view_list(s, node->a);
        if (list) type = element(list->ref.type);
    }
    return callable_view_rule(type) ? type : UNKNOWN;
}

Ref view_argument(Check *s, Node *node, Type type, Receivers **keep) {
    if (type & LIST) return borrow_list(s, node, type, keep, false, 0);
    return borrow_object(s, node, type, keep, 0, false);
}

bool bind_view(Check *s, Node *n, Type declared) {
    Node *source = n->b;
    if (!declared) {
        if (source->kind == IDENT) {
            Variable *v = lookup(s, source->token, false);
            if (v) declared = v->ref.type;
        } else if (source->kind == INDEX) {
            Variable *list = named_view_list(s, source->a);
            if (list) declared = element(list->ref.type);
        }
    }
    Record *view = record(list_leaf(declared));
    if (!view || !view->view_of) return false;
    Token *name = n->a->token;
    bool rebind = n->mode == 2 && callable_view_rule(list_leaf(declared));
    if ((n->mode == 2 && !rebind) || n->mode == 3) error(name, "a dynamic view is a read-only borrow");
    Receivers *owners = NULL;
    int dst = slots(s, name, 1);
    Ref input = declared & LIST ? borrow_list(s, source, declared, &owners, true, 0) :
                                borrow_object(s, source, declared, &owners, dst, true);
    Variable *v = declare(s, name, reference(dst, declared), !rebind);
    v->explicit_mut = rebind;
    if (dst != input.slot) emit(s, name, COPY, dst, input.slot, 0, declared);
    emit(s, name, WRITE_BINDING, dst, 0, 0, 0);
    track_view(s, v, owners);
    return true;
}

static void keep_owners(Check *s, Variable *v, Receivers *added, Token *site);

bool rebind_view(Check *s, Node *n, Variable *v) {
    Type type = v->ref.type;
    if (!callable_view_rule(list_leaf(type))) return false;
    Token *name = n->a->token;
    if (n->kind != ASSIGN || n->mode || n->type) error(name, "a function value can only be replaced with '='");
    writable(s, v, name, false);
    Receivers *added = NULL;
    Ref input = type & LIST ? borrow_list(s, n->b, type, &added, true, n->b->kind == ARRAY ? v->ref.slot : 0) :
                              borrow_object(s, n->b, type, &added, v->ref.slot, true);
    if (input.slot != v->ref.slot) emit(s, name, COPY, v->ref.slot, input.slot, 0, type);
    emit(s, name, WRITE_BINDING, v->ref.slot, 0, 0, 0);
    keep_owners(s, v, added, n->b->token);
    return true;
}

static void reused_lambda(Check *s, Variable *v, Node *source) {
    Instruction *made = s->instance->last;
    if (source->kind == IDENT || source->kind == INDEX || !made || made->op != BORROW_VIEW || !made->receiver ||
        !made->receiver->count)
        return;
    for (Loop *loop = s->loop; loop; loop = loop->outer)
        for (Variable *at = loop->scope; at; at = at->next)
            if (at == v)
                error(source->token, "every pass of the loop would put the same lambda into '%s', so give it a binding "
                      "outside the loop", v->name->text);
}

static void keep_owners(Check *s, Variable *v, Receivers *added, Token *site) {
    Receivers *roots[2] = {view_owners(s, v), added};
    Token *name = v->name;
    for (Loop *loop = s->loop; loop && roots[1]; loop = loop->outer) {
        bool outside = false;
        for (Variable *at = loop->scope; at && !outside; at = at->next) outside = at == v;
        if (!outside) continue;
        for (Variable *at = s->vars; at && at != loop->scope; at = at->next)
            for (int j = 0; j < roots[1]->count; ++j)
                if (at->ref.slot == roots[1]->items[j].slot)
                    error(site, "'%s' is declared again in each pass of the loop, so '%s' cannot keep "
                          "borrowing it after the pass", at->name->text, name->text);
    }
    Receivers *owners = merge_receivers(s, roots, 2);
    for (Loan *loan = s->loans; loan; loan = loan->next)
        if (loan->view == v) {
            loan->owners = owners;
            return;
        }
    track_view(s, v, owners);
}

Ref append_view(Check *s, Node *n, Variable *v) {
    Token *t = n->name;
    if (!n->b || n->b->next || n->b->name) error(t, "append takes one function value");
    writable(s, v, t, false);
    Receivers *added = NULL;
    Ref item = borrow_object(s, n->b->a, element(v->ref.type), &added, 0, true);
    reused_lambda(s, v, n->b->a);
    emit(s, t, MUTATE_BINDING, v->ref.slot, 0, 0, 0);
    Instruction *append = emit(s, t, APPEND, v->ref.slot, item.slot, 0, v->ref.type);
    append->contract = record(element(v->ref.type));
    fallible(s, append, ERROR);
    keep_owners(s, v, added, n->b->a->token);
    return reference(0, VOID);
}

void set_view(Check *s, Node *n, Variable *v) {
    Node *place = n->a;
    if (n->kind != ASSIGN || n->mode || n->type)
        error(place->token, "a function value can only be replaced with '='");
    writable(s, v, place->a->token, false);
    bool relative;
    Ref index = index_value(s, place->b, &relative);
    Receivers *added = NULL;
    Ref item = borrow_object(s, n->b, element(v->ref.type), &added, 0, true);
    reused_lambda(s, v, n->b);
    emit(s, place->token, MUTATE_BINDING, v->ref.slot, 0, 0, 0);
    Instruction *store = emit(s, place->token, SET, v->ref.slot, item.slot, index.slot,
                              v->ref.type | (relative ? RELATIVE : 0));
    store->contract = record(element(v->ref.type));
    fallible(s, store, ERROR | PANIC);
    keep_owners(s, v, added, n->b->token);
}

Dispatch *dispatch(Check *s, Function *method, Record *view, Type *types) {
    Program *program = s->program;
    Record *base = view->view_of;
    for (int j = 1; j < method->count; ++j)
        if (!method->params[j].type) error(method->name, "dynamic methods require typed arguments");
    uint64_t text_views = view_arguments(method, types);
    for (Dispatch *d = program->dispatches; d; d = d->next) {
        if (d->contract == method && d->base == base && d->context == s->context &&
            d->profile == s->profile && d->text_views == text_views) return d;
    }
    Dispatch *d = allocate(sizeof(Dispatch));
    d->base = base;
    d->profile = s->profile;
    d->contract = method;
    d->context = s->context;
    d->text_views = text_views;
    d->index = view_root(base)->method_count++;
    d->next = program->dispatches;
    program->dispatches = d;
    size_t n = 0;
    for (Module *m = program->modules; m; m = m->next)
        for (Record *r = m->records; r; r = r->next)
            if (derives(r, base)) ++n;
    d->targets = allocate(n * sizeof(Instance *));
    d->receivers = allocate(n * sizeof(Record *));
    for (Module *m = program->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            if (!derives(r, base)) continue;
            Function *f = find_method(r, method->name);
            if (!f || operator_function(f) || updates_receiver(f))
                error(r->name, "missing implementation of '%s'", method->name->text);
            d->receivers[d->count] = r;
            d->targets[d->count] = specialize_profile(program, f, types, s->call_depth + 1, s->context, s->profile);
            ++d->count;
        }
    }
    return d;
}
