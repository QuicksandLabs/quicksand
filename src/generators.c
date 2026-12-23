#include "check.h"
#include "context.h"

typedef struct GeneratorCapture {
    Token *name;
    Ref value;
    struct GeneratorCapture *next;
} GeneratorCapture;

typedef struct StoredGenerator {
    Type item, result;
    Node *expression;
    Ref index, end, active, source;
    Token *source_name;
    GeneratorCapture *captures, *last_capture;
    unsigned count;
} StoredGenerator;

static Ref local_slot(Check *s, Token *site, Ref value) {
    Ref slot = reference(slots(s, site, value_slots(value.type)), value.type);
    emit(s, site, COPY, slot.slot, value.slot, 0, slot.type);
    return slot;
}

static void capture(Check *s, StoredGenerator *state, Token *name) {
    for (GeneratorCapture *at = state->captures; at; at = at->next)
        if (is(name, at->name->text)) return;
    Variable *v = lookup(s, name, false);
    if (!v || v->generator || v->owner || v->collection || v->payload ||
        (!integer(v->ref.type) && !floating(v->ref.type) && unqualified(v->ref.type) != BOOL))
        unsupported(name, "capturing a name other than a number or bool variable in a stored generator");
    v->generator_capture = true;
    if (state->count == MAX_ARGS) error(name, "too many captures in a stored generator");
    GeneratorCapture *entry = allocate(sizeof(*entry));
    *entry = (GeneratorCapture){.name = v->name, .value = local_slot(s, name, lookup(s, name, true)->ref)};
    if (state->last_capture) state->last_capture->next = entry;
    else state->captures = entry;
    state->last_capture = entry;
    ++state->count;
}

static void check_closed(Check *s, StoredGenerator *state, Node *n, Token *index, unsigned depth) {
    if (!n) return;
    if (depth >= MAX_DEPTH) error(n->token, "stored generator expression too deep");
    switch (n->kind) {
    case IDENT:
        if (is(n->token, index->text)) return;
        capture(s, state, n->token);
        return;
    case LITERAL:
        if (n->token->kind == NUMBER || n->token->kind == REAL || n->token->kind == STRING || is(n->token, "true") ||
            is(n->token, "false"))
            return;
        break;
    case UNARY: case BINARY: case CONDITIONAL:
        check_closed(s, state, n->a, index, depth + 1);
        check_closed(s, state, n->b, index, depth + 1);
        check_closed(s, state, n->c, index, depth + 1);
        return;
    case CHAIN:
        check_closed(s, state, n->a, index, depth + 1);
        for (Node *part = n->b; part; part = part->next) check_closed(s, state, part->a, index, depth + 1);
        return;
    case TUPLE:
        for (Node *part = n->a; part; part = part->next) {
            if (part->name) break;
            check_closed(s, state, part->a, index, depth + 1);
        }
        if (n->a && n->a->name) break;
        return;
    case CALL:
        if (n->a->kind != IDENT || lookup(s, n->a->token, false)) break;
        for (Node *part = n->b; part; part = part->next) {
            if (part->name || part->mode) break;
            check_closed(s, state, part->a, index, depth + 1);
        }
        return;
    default:
        break;
    }
    unsupported(n->token, "a value other than numbers, bools, strings and plain records or tuples of them in a stored generator");
}

static Check generator_scope(Check *s, StoredGenerator *state, Token *index, Ref value) {
    Check scope = *s;
    scope.vars = NULL;
    scope.loans = NULL;
    scope.receivers = (ReceiverRange){0};
    for (GeneratorCapture *at = state->captures; at; at = at->next)
        declare(&scope, at->name, at->value, true)->parameter = true;
    declare(&scope, index, value, true)->parameter = true;
    return scope;
}

static bool plain_yield(Type type) {
    if (integer(type) || floating(type) || unqualified(type) == BOOL || byte_string(type)) return true;
    Record *r = record(type);
    if (!r || r->tag_type || r->callable || r->view_of || r->capability || r->destroyers || r->borrows ||
        r->links || r->pool || r->refinement || r->quantity)
        return false;
    for (int j = 0; j < r->count; ++j)
        if (!plain_yield(r->fields[j].type)) return false;
    return r->count > 0;
}

static Type result_type(Check *s, StoredGenerator *state, Node *generator, Type item) {
    Instance scratch = {.function = s->instance->function, .slots = s->instance->slots};
    Check check = *s;
    check.instance = &scratch;
    check.unevaluated = true;
    check.handler = NULL;
    check.handled = 0;
    Ref probe = reference(slots(&check, generator->name, 1), item);
    Check scope = generator_scope(&check, state, generator->name, probe);
    if (generator->c) predicate(&scope, generator->c);
    Type result = value(&scope, generator->a, UNKNOWN).type;
    if (!plain_yield(result))
        unsupported(generator->a->token, "a stored generator yield other than numbers, bools, strings and plain records or tuples of them");
    return result;
}

void bind_range_generator(Check *s, Node *assignment) {
    Node *generator = assignment->b;
    Token *name = assignment->a->token;
    if (s->comptime_budget || pure_clause(s))
        unsupported(name, "a stored generator outside an executable body");
    if (assignment->type || assignment->bound || assignment->name || assignment->row_layout ||
        (assignment->mode && assignment->mode != 1))
        unsupported(name, "an annotated or reassignable stored generator binding");
    Node *range = generator->b;
    Variable *list = range->kind == IDENT ? lookup(s, range->token, false) : NULL;
    Type element_type = list ? list->ref.type & ~(Type)TAINT : 0;
    bool scalars = list && !list->generator && !list->owner && !list->collection && list_depth(element_type) == 1 &&
                   (integer(element(element_type)) || floating(element(element_type)) ||
                    element(element_type) == BOOL);
    if (generator->d || is(generator->name, "_") || (range->kind != RANGE && !scalars))
        unsupported(generator->token, "storing a generator other than a scalar over an integer range or a named list");
    if (lookup(s, generator->name, false)) error(generator->name, "cannot shadow '%s'", generator->name->text);
    StoredGenerator *state = allocate(sizeof(*state));
    check_closed(s, state, generator->a, generator->name, 0);
    check_closed(s, state, generator->c, generator->name, 0);
    if (scalars) {
        Ref source = lookup(s, range->token, true)->ref;
        list->generator_capture = true;
        int length = slots(s, name, 1);
        emit(s, name, LENGTH, length, source.slot, 0, 0);
        Ref count = convert(s, range->token, reference(length, I32), I64, false);
        Ref zero = constant(s, name, I64, 0), one = constant(s, name, I64, 1);
        state->item = element(source.type);
        state->source = source;
        state->source_name = range->token;
        state->result = result_type(s, state, generator, state->item);
        state->expression = generator;
        state->index = local_slot(s, name, zero);
        state->end = local_slot(s, name, math_op(s, name, SUB, count, one));
        state->active = local_slot(s, name, compare(s, name, LT, zero, count));
        Variable *variable = declare(s, name, reference(state->index.slot, UNKNOWN), true);
        variable->generator = state;
        emit(s, name, WRITE_BINDING, variable->ref.slot, 0, 0, 0);
        return;
    }
    Ref lo = value(s, range->a, UNKNOWN);
    Ref hi = value(s, range->b, UNKNOWN);
    Type item = type_concrete_join(lo.type, hi.type, range->token);
    if (!integer(item) || (item & TAINT)) error(range->token, "expected untainted integer range endpoints");
    Type counter = width(item) < 64 ? I64 : item;
    lo = convert(s, range->token, lo, counter, false);
    hi = convert(s, range->token, hi, counter, false);
    state->item = item;
    state->result = result_type(s, state, generator, item);
    state->expression = generator;
    state->index = local_slot(s, name, lo);
    state->end = local_slot(s, name, hi);
    state->active = local_slot(s, name, compare(s, name, LE, lo, hi));
    Variable *variable = declare(s, name, reference(state->index.slot, UNKNOWN), true);
    variable->generator = state;
    emit(s, name, WRITE_BINDING, variable->ref.slot, 0, 0, 0);
}

bool reverse_iterator_expression(Node *n) {
    return n && n->kind == METHOD && is(n->name, "reverse_iter") && is(n->token, ".");
}

void bind_reverse_iterator(Check *s, Node *assignment) {
    Node *iterator = assignment->b;
    Token *name = assignment->a->token;
    if (iterator->b) error(iterator->name, "reverse_iter expects no arguments");
    if (s->comptime_budget || pure_clause(s))
        unsupported(name, "a stored reverse iterator outside an executable body");
    if (assignment->type || assignment->bound || assignment->name || assignment->row_layout ||
        (assignment->mode && assignment->mode != 1))
        unsupported(name, "an annotated or reassignable stored reverse iterator binding");
    Ref base = value(s, iterator->a, UNKNOWN);
    if (!sequence(base.type) || view_list(base.type))
        error(iterator->name, "reverse_iter requires a list or string");
    if (linear(element(base.type))) error(iterator->name, "a reverse iterator cannot yield linear values");
    StoredGenerator *state = allocate(sizeof(*state));
    state->source = snapshot(s, name, base, false);
    state->item = state->result = element(base.type);
    state->index = reference(slots(s, name, 1), I64);
    emit(s, name, LENGTH, state->index.slot, state->source.slot, 0, 0);
    Ref binding = reference(state->source.slot, UNKNOWN);
    inherit_text_view_origins(&binding, state->source);
    Variable *variable = declare(s, name, binding, true);
    variable->generator = state;
    emit(s, name, WRITE_BINDING, variable->ref.slot, 0, 0, 0);
}

static Ref pull_reverse(Check *s, Token *site, StoredGenerator *state, Label *empty) {
    jump(s, site, IF_FALSE, state->index.slot, empty);
    charge_work(s, site);
    Ref one = constant(s, site, I64, 1);
    emit(s, site, MATH, state->index.slot, state->index.slot, one.slot, I64 | (SUB << 8));
    Variable element = {.collection = (uint16_t)state->source.slot,
                        .index = (uint16_t)state->index.slot,
                        .collection_type = state->source.type,
                        .ref = reference(0, state->item)};
    inherit_text_view_origins(&element.ref, state->source);
    return iteration_item(s, site, &element);
}

static Ref pull_generator(Check *s, Token *site, Variable *variable, Label *empty) {
    StoredGenerator *state = variable->generator;
    variable->used = true;
    observe_text_view(s, variable, site);
    emit(s, site, READ_BINDING, 0, variable->ref.slot, 0, 0);
    if (!state->expression) return pull_reverse(s, site, state, empty);
    Node *generator = state->expression;
    Label *pull = label(), *evaluate = label(), *done = label();
    Label *filtered = generator->c ? label() : NULL;
    bind_label(s, pull);
    jump(s, site, IF_FALSE, state->active.slot, empty);
    charge_work(s, site);
    Ref item;
    if (state->source.type) {
        item = reference(slots(s, site, 1), state->item);
        emit(s, state->source_name, READ_BINDING, 0, state->source.slot, 0, 0);
        emit(s, site, GET, item.slot, state->source.slot, state->index.slot, list_info(state->source.type));
    } else item = local_slot(s, site, reference(state->index.slot, state->item));
    Ref more = compare(s, site, NE, state->index, state->end);
    jump(s, site, IF_FALSE, more.slot, evaluate);
    Ref one = constant(s, site, state->index.type, 1);
    emit(s, site, MATH, state->index.slot, state->index.slot, one.slot, state->index.type | (ADD << 8));
    bind_label(s, evaluate);
    emit(s, site, CONSTANT, state->active.slot, 0, 0, 0);
    Check scope = generator_scope(s, state, generator->name, item);
    if (filtered) branch_condition(&scope, generator->token, IF_FALSE, generator->c, filtered, 0);
    Ref yielded = value(&scope, generator->a, UNKNOWN);
    Ref result = local_slot(s, site, yielded);
    if (result.type != state->result) error(site, "stored generator result type changed");
    emit(s, site, COPY, state->active.slot, more.slot, 0, BOOL);
    jump(s, site, JUMP, 0, done);
    if (filtered) {
        bind_label(s, filtered);
        emit(s, site, COPY, state->active.slot, more.slot, 0, BOOL);
        jump(s, site, JUMP, 0, pull);
    }
    bind_label(s, done);
    return result;
}

Ref next_range_generator(Check *s, Node *n, Variable *variable) {
    Token *site = n->name;
    if (!is(site, "next") || n->b || is(n->token, "->"))
        error(site, "a stored generator only supports .next() without arguments");
    if (s->contract || s->comptime_budget)
        unsupported(site, "pulling a stored generator in a contract or comptime");
    if (s->lifting) unsupported(site, "hoisting a stored generator pull");
    if (variable->borrowed) error(site, "a stored generator is already borrowed for iteration");
    Label *empty = label(), *done = label();
    Ref result = pull_generator(s, site, variable, empty);
    jump(s, site, JUMP, 0, done);
    bind_label(s, empty);
    fallible(s, emit(s, site, FAIL, 0, 0, 0, NONE), NONE);
    bind_label(s, done);
    return result;
}

bool iterate_stored_generator(Check *s, Node *n) {
    if (n->b->kind != IDENT) return false;
    Variable *variable = lookup(s, n->b->token, false);
    if (!variable || !variable->generator) return false;
    Token *site = n->token;
    Record *row = n->a ? record(variable->generator->result) : NULL;
    if (n->a && (!row || !row->tuple)) error(site, "multiple loop variables require a generator of tuples");
    if (n->alignment || n->unroll || n->peel || n->interleave || (s->switching && s->switching->b == n))
        unsupported(site, "optimization directives on iteration over a stored generator");
    if (variable->borrowed) error(site, "a stored generator is already borrowed for iteration");
    variable->borrowed = true;
    bool bounded = false;
    Ref remaining = loop_limit(s, n->bound, &bounded);
    Loop loop = {.step = label(), .end = label(), .node = n, .outer = s->loop,
                 .scope = s->vars, .entry_clock = s->write_clock};
    Label *start = label();
    s->loop = &loop;
    invariants(s, n);
    loop_header(s, &loop, start);
    Ref item = pull_generator(s, n->b->token, variable, loop.end);
    charge_iteration(s, n->bound, remaining, false);
    if (row) {
        int count = 1;
        for (Node *extra = n->a; extra; extra = extra->next) ++count;
        if (count != row->count) error(n->a->token, "expected %d loop variables for this tuple", row->count);
        Node *extra = n->a;
        for (int j = 0; j < count; ++j) {
            Token *name = j ? extra->token : n->name;
            if (j) extra = extra->next;
            if (is(name, "_")) continue;
            Ref field = field_ref(item, row->fields[j]);
            declare(s, name, local_slot(s, name, field), false)->parameter = true;
        }
    } else if (!is(n->name, "_")) {
        Ref binding = local_slot(s, n->name, item);
        declare(s, n->name, binding, false)->parameter = true;
    }
    statement(s, n->d);
    leave(s, loop.scope);
    bind_label(s, loop.step);
    invariants(s, n);
    jump(s, site, JUMP, 0, start);
    if (loop.motion) unsupported(site, "hoisting out of a stored generator loop");
    bind_label(s, loop.end);
    finish_text_view_loop(&loop);
    s->loop = loop.outer;
    variable->borrowed = false;
    return true;
}
