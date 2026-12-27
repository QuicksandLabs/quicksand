#include "check.h"
#include "pointers.h"
#include "links.h"
#include "context.h"
#include "usage.h"

typedef struct GeneratorCapture {
    Token *name;
    Ref value;
    struct GeneratorCapture *next;
} GeneratorCapture;

enum { MAX_CLAUSES = 8 };

typedef struct {
    Node *clause;
    Type item, counter;
    Ref index, end, active, current, source;
} ClauseState;

typedef struct StoredGenerator {
    Type item, result;
    Node *expression;
    Ref index, end, active, source;
    Token *source_name;
    GeneratorCapture *captures, *last_capture;
    Variable *upstream;
    uint8_t table;
    unsigned count;
    ClauseState *clauses;
    unsigned clause_count;
    Ref alive, started;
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
        (!integer(v->ref.type) && !floating(v->ref.type) && unqualified(v->ref.type) != BOOL &&
         !byte_string(v->ref.type)))
        unsupported(name, "capturing a name other than a number, bool or string variable in a stored generator");
    v->generator_capture = true;
    if (state->count == MAX_ARGS) error(name, "too many captures in a stored generator");
    GeneratorCapture *entry = allocate(sizeof(*entry));
    *entry = (GeneratorCapture){.name = v->name, .value = local_slot(s, name, lookup(s, name, true)->ref)};
    if (state->last_capture) state->last_capture->next = entry;
    else state->captures = entry;
    state->last_capture = entry;
    ++state->count;
}

static void check_closed(Check *s, StoredGenerator *state, Node *n, Token *index, unsigned depth);

static bool closed_arguments(Check *s, StoredGenerator *state, Node *arguments, Token *index, unsigned depth) {
    for (Node *part = arguments; part; part = part->next)
        if (part->name || part->mode) return false;
    for (Node *part = arguments; part; part = part->next) check_closed(s, state, part->a, index, depth + 1);
    return true;
}

static void check_closed(Check *s, StoredGenerator *state, Node *n, Token *index, unsigned depth) {
    if (!n) return;
    if (depth >= MAX_DEPTH) error(n->token, "stored generator expression too deep");
    switch (n->kind) {
    case IDENT:
        if (is(n->token, index->text)) return;
        for (unsigned j = 0; j < state->clause_count; ++j)
            if (is(n->token, state->clauses[j].clause->name->text)) return;
        for (Node *extra = state->expression ? state->expression->d : NULL; extra; extra = extra->next)
            if (is(n->token, extra->token->text)) return;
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
    case INTERPOLATE:
        for (Node *part = n->a; part; part = part->next)
            if (part->kind != LITERAL || (part->token->kind != PART && part->token->kind != TAIL))
                check_closed(s, state, part, index, depth + 1);
        return;
    case TUPLE:
        if (!closed_arguments(s, state, n->a, index, depth)) break;
        return;
    case FIELD:
        check_closed(s, state, n->a, index, depth + 1);
        return;
    case METHOD:
        check_closed(s, state, n->a, index, depth + 1);
        if (!closed_arguments(s, state, n->b, index, depth)) break;
        return;
    case CALL:
        if (n->a->kind != IDENT || lookup(s, n->a->token, false)) break;
        if (!closed_arguments(s, state, n->b, index, depth)) break;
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
    Node *extra = state->expression ? state->expression->d : NULL;
    if (!extra) {
        declare(&scope, index, value, true)->parameter = true;
        return scope;
    }
    Record *r = record(value.type);
    int count = 1;
    for (Node *name = extra; name; name = name->next) ++count;
    if (!r || !r->tuple) error(extra->token, "multiple generator variables require a source of tuples");
    if (r->count != count) error(extra->token, "expected %d generator variables for this tuple", r->count);
    for (int j = 0; j < count; ++j) {
        Token *name = j ? extra->token : index;
        if (j) extra = extra->next;
        if (!is(name, "_")) declare(&scope, name, field_ref(value, r->fields[j]), true)->parameter = true;
    }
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
    check.typed_handled = (OutcomeRow){0};
    Ref probe = reference(slots(&check, generator->name, value_slots(item)), item);
    Check scope = generator_scope(&check, state, generator->name, probe);
    if (generator->c) predicate(&scope, generator->c);
    Type result = value(&scope, generator->a, UNKNOWN).type;
    if (!plain_yield(result))
        unsupported(generator->a->token, "a stored generator yield other than numbers, bools, strings and plain records or tuples of them");
    return result;
}

static Check clause_scope(Check *s, StoredGenerator *state, unsigned upto, const Ref *currents) {
    Check scope = *s;
    scope.vars = NULL;
    scope.loans = NULL;
    scope.receivers = (ReceiverRange){0};
    for (GeneratorCapture *at = state->captures; at; at = at->next)
        declare(&scope, at->name, at->value, true)->parameter = true;
    for (unsigned j = 0; j < upto; ++j)
        if (!is(state->clauses[j].clause->name, "_"))
            declare(&scope, state->clauses[j].clause->name, currents[j], true)->parameter = true;
    return scope;
}

static Variable *clause_list(Check *s, Node *range) {
    Variable *list = range->kind == IDENT ? lookup(s, range->token, false) : NULL;
    Type type = list ? list->ref.type & ~(Type)TAINT : 0;
    if (!list || list->generator || list->owner || list->collection || list_depth(type) != 1 || view_list(type) ||
        !plain_yield(element(type)))
        return NULL;
    return list;
}

static void start_clause(Check *s, Check *scope, ClauseState *c, Token *site) {
    Node *range = c->clause->b;
    if (c->source.type) {
        int length = slots(s, site, 1);
        emit(s, site, READ_BINDING, 0, c->source.slot, 0, 0);
        emit(s, site, LENGTH, length, c->source.slot, 0, 0);
        Ref count = convert(s, site, reference(length, I32), I64, false);
        Ref zero = constant(s, site, I64, 0), one = constant(s, site, I64, 1);
        emit(s, site, COPY, c->index.slot, zero.slot, 0, I64);
        emit(s, site, COPY, c->end.slot, math_op(s, site, SUB, count, one).slot, 0, I64);
        emit(s, site, COPY, c->active.slot, compare(s, site, LT, zero, count).slot, 0, BOOL);
        return;
    }
    Ref lo = value(scope, range->a, UNKNOWN), hi = value(scope, range->b, UNKNOWN);
    Type item = type_concrete_join(lo.type, hi.type, range->token);
    if (item != c->item) error(range->token, "stored generator clause type changed");
    lo = convert(s, range->token, lo, c->counter, false);
    hi = convert(s, range->token, hi, c->counter, false);
    emit(s, site, COPY, c->index.slot, lo.slot, 0, c->counter);
    emit(s, site, COPY, c->end.slot, hi.slot, 0, c->counter);
    emit(s, site, COPY, c->active.slot, compare(s, site, LE, lo, hi).slot, 0, BOOL);
}

static void bind_clause_generator(Check *s, Node *assignment, unsigned count) {
    Node *generator = assignment->b;
    Token *name = assignment->a->token;
    if (count > MAX_CLAUSES) unsupported(generator->token, "more than 8 for clauses in a stored generator");
    StoredGenerator *state = allocate(sizeof(*state));
    state->expression = generator;
    state->clauses = allocate(count * sizeof(ClauseState));
    Node *clause = generator;
    for (unsigned j = 0; j < count; ++j, clause = clause->a) {
        if (clause->d || is(clause->name, "_"))
            unsupported(clause->token, "destructuring in a stored generator with several for clauses");
        if (lookup(s, clause->name, false)) error(clause->name, "cannot shadow '%s'", clause->name->text);
        for (unsigned k = 0; k < j; ++k)
            if (is(clause->name, state->clauses[k].clause->name->text))
                error(clause->name, "duplicate generator variable '%s'", clause->name->text);
        state->clauses[j].clause = clause;
        state->clause_count = j + 1;
        Variable *list = clause_list(s, clause->b);
        if (clause->b->kind != RANGE && !list)
            unsupported(clause->token, "a for clause in a stored generator other than one over an integer range or a named list");
        if (list) {
            list->generator_capture = true;
            list->used = true;
            state->clauses[j].source = list->ref;
            state->clauses[j].item = element(list->ref.type);
            state->clauses[j].counter = I64;
        } else {
            check_closed(s, state, clause->b->a, clause->name, 0);
            check_closed(s, state, clause->b->b, clause->name, 0);
        }
        check_closed(s, state, clause->c, clause->name, 0);
    }
    Node *value_node = clause;
    check_closed(s, state, value_node, generator->name, 0);
    Instance scratch = {.function = s->instance->function, .slots = s->instance->slots};
    Check check = *s;
    check.instance = &scratch;
    check.unevaluated = true;
    check.handler = NULL;
    check.handled = 0;
    check.typed_handled = (OutcomeRow){0};
    Ref probes[MAX_CLAUSES];
    for (unsigned j = 0; j < count; ++j) {
        ClauseState *c = &state->clauses[j];
        if (!c->source.type) {
            Check scope = clause_scope(&check, state, j, probes);
            Ref lo = value(&scope, c->clause->b->a, UNKNOWN), hi = value(&scope, c->clause->b->b, UNKNOWN);
            c->item = type_concrete_join(lo.type, hi.type, c->clause->b->token);
            if (!integer(c->item) || (c->item & TAINT))
                error(c->clause->b->token, "expected untainted integer range endpoints");
            c->counter = width(c->item) < 64 ? I64 : c->item;
        }
        probes[j] = reference(slots(&check, c->clause->name, value_slots(c->item)), c->item);
        if (c->clause->c) {
            Check filter = clause_scope(&check, state, j + 1, probes);
            predicate(&filter, c->clause->c);
        }
    }
    Check scope = clause_scope(&check, state, count, probes);
    state->result = value(&scope, value_node, UNKNOWN).type;
    if (!plain_yield(state->result))
        unsupported(value_node->token, "a stored generator yield other than numbers, bools, strings and plain records or tuples of them");
    for (unsigned j = 0; j < count; ++j) {
        ClauseState *c = &state->clauses[j];
        c->index = reference(slots(s, name, 1), c->counter);
        c->end = reference(slots(s, name, 1), c->counter);
        c->active = local_slot(s, name, constant(s, name, BOOL, 0));
        c->current = reference(slots(s, name, value_slots(c->item)), c->item);
    }
    Ref none[1] = {{0}};
    Check outer = clause_scope(s, state, 0, none);
    start_clause(s, &outer, &state->clauses[0], name);
    state->alive = local_slot(s, name, constant(s, name, BOOL, 1));
    state->started = local_slot(s, name, constant(s, name, BOOL, 0));
    Variable *variable = declare(s, name, reference(state->alive.slot, UNKNOWN), true);
    variable->generator = state;
    emit(s, name, WRITE_BINDING, variable->ref.slot, 0, 0, 0);
}

static Ref pull_clauses(Check *s, Token *site, StoredGenerator *state, Label *empty) {
    unsigned count = state->clause_count;
    Label *next[MAX_CLAUSES] = {0}, *done = label();
    for (unsigned j = 0; j < count; ++j) next[j] = label();
    Ref currents[MAX_CLAUSES];
    for (unsigned j = 0; j < count; ++j) currents[j] = state->clauses[j].current;
    jump(s, site, IF_FALSE, state->alive.slot, empty);
    emit(s, site, CONSTANT, state->alive.slot, 0, 0, 0);
    jump(s, site, IF_FALSE, state->started.slot, next[0]);
    jump(s, site, JUMP, 0, next[count - 1]);
    Ref result = {0};
    for (unsigned j = 0; j < count; ++j) {
        ClauseState *c = &state->clauses[j];
        bind_label(s, next[j]);
        charge_work(s, site);
        Label *more_label = label(), *have = label();
        jump(s, site, IF_TRUE, c->active.slot, have);
        jump(s, site, JUMP, 0, j ? next[j - 1] : empty);
        bind_label(s, have);
        if (c->source.type) {
            emit(s, site, READ_BINDING, 0, c->source.slot, 0, 0);
            if (row_record(c->source.type)) {
                Ref row = row_get(s, site, c->source, c->index.slot, 0, false);
                emit(s, site, COPY, c->current.slot, row.slot, 0, c->item);
            } else emit(s, site, GET, c->current.slot, c->source.slot, c->index.slot, list_info(c->source.type));
        } else emit(s, site, COPY, c->current.slot, c->index.slot, 0, c->item);
        Ref more = compare(s, site, NE, c->index, c->end);
        emit(s, site, COPY, c->active.slot, more.slot, 0, BOOL);
        jump(s, site, IF_FALSE, more.slot, more_label);
        Ref one = constant(s, site, c->counter, 1);
        emit(s, site, MATH, c->index.slot, c->index.slot, one.slot, c->counter | (ADD << 8));
        bind_label(s, more_label);
        Check scope = clause_scope(s, state, j + 1, currents);
        if (c->clause->c) branch_condition(&scope, c->clause->token, IF_FALSE, c->clause->c, next[j], 0);
        if (j + 1 < count) {
            start_clause(s, &scope, &state->clauses[j + 1], site);
            jump(s, site, JUMP, 0, next[j + 1]);
        } else {
            Node *value_node = c->clause->a;
            Ref yielded = value(&scope, value_node, UNKNOWN);
            if (yielded.type != state->result) error(site, "stored generator result type changed");
            result = local_slot(s, site, yielded);
            Ref yes = constant(s, site, BOOL, 1);
            emit(s, site, COPY, state->alive.slot, yes.slot, 0, BOOL);
            emit(s, site, COPY, state->started.slot, yes.slot, 0, BOOL);
            jump(s, site, JUMP, 0, done);
        }
    }
    bind_label(s, done);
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
    unsigned clauses = 1;
    for (Node *clause = generator->a; clause && clause->kind == FOR_CLAUSE; clause = clause->a) ++clauses;
    if (clauses > 1) {
        bind_clause_generator(s, assignment, clauses);
        return;
    }
    Node *range = generator->b;
    Node *keyed = range->kind == METHOD && !range->b && range->a->kind == IDENT &&
                  (is(range->name, "items") || is(range->name, "values") || is(range->name, "keys")) ? range->a : range;
    Variable *dictionary = keyed->kind == IDENT ? lookup(s, keyed->token, false) : NULL;
    if (dictionary && (!table_type(dictionary->ref.type) || dictionary->generator || dictionary->owner ||
                       dictionary->collection || (keyed != range && !table_item(dictionary->ref.type) &&
                                                  !is(range->name, "keys"))))
        dictionary = NULL;
    if (dictionary) {
        bool pairs = keyed != range && is(range->name, "items");
        bool values = keyed != range && is(range->name, "values");
        Type key = table_key(dictionary->ref.type) | table_taint(dictionary->ref.type);
        Type item = table_item(dictionary->ref.type) | table_taint(dictionary->ref.type);
        if (!plain_yield(key) || ((pairs || values) && !plain_yield(item)))
            unsupported(generator->token, "a stored generator over a dictionary whose keys or values are not numbers, bools or strings");
        if (pairs != (generator->d != NULL) || (generator->d && generator->d->next))
            error(generator->token, "dictionary items() requires a key and a value binding");
        if (lookup(s, generator->name, false)) error(generator->name, "cannot shadow '%s'", generator->name->text);
        StoredGenerator *state = allocate(sizeof(*state));
        state->expression = generator;
        state->table = pairs ? 3 : values ? 2 : 1;
        if (pairs) {
            if (lookup(s, generator->d->token, false))
                error(generator->d->token, "cannot shadow '%s'", generator->d->token->text);
            Field fields[2] = {{.type = key}, {.type = item}};
            state->item = tuple_type(generator->token, fields, 2);
        } else state->item = values ? item : key;
        check_closed(s, state, generator->a, generator->name, 0);
        check_closed(s, state, generator->c, generator->name, 0);
        dictionary->generator_capture = true;
        dictionary->used = true;
        state->source = dictionary->ref;
        state->source_name = keyed->token;
        state->result = result_type(s, state, generator, state->item);
        state->index = local_slot(s, name, constant(s, name, I64, 0));
        state->active = local_slot(s, name, constant(s, name, BOOL, 1));
        Variable *variable = declare(s, name, reference(state->index.slot, UNKNOWN), true);
        variable->generator = state;
        emit(s, name, WRITE_BINDING, variable->ref.slot, 0, 0, 0);
        return;
    }
    Variable *list = range->kind == IDENT ? lookup(s, range->token, false) : NULL;
    Variable *upstream = list && list->generator ? list : NULL;
    Type element_type = list ? list->ref.type & ~(Type)TAINT : 0;
    bool scalars = list && !list->generator && !list->owner && !list->collection && list_depth(element_type) == 1 &&
                   !view_list(element_type) && plain_yield(element(element_type));
    if ((generator->d && range->kind == RANGE) || (is(generator->name, "_") && !generator->d) ||
        (range->kind != RANGE && !scalars && !upstream))
        unsupported(generator->token,
                    "storing a generator other than one over an integer range, a named list or another stored generator");
    if (lookup(s, generator->name, false)) error(generator->name, "cannot shadow '%s'", generator->name->text);
    StoredGenerator *state = allocate(sizeof(*state));
    for (Node *extra = generator->d; extra; extra = extra->next)
        if (lookup(s, extra->token, false)) error(extra->token, "cannot shadow '%s'", extra->token->text);
    state->expression = generator;
    check_closed(s, state, generator->a, generator->name, 0);
    check_closed(s, state, generator->c, generator->name, 0);
    if (upstream) {
        upstream->used = true;
        state->upstream = upstream;
        state->item = upstream->generator->result;
        state->result = result_type(s, state, generator, state->item);
        state->expression = generator;
        state->active = local_slot(s, name, constant(s, name, BOOL, 1));
        Variable *variable = declare(s, name, reference(state->active.slot, UNKNOWN), true);
        variable->generator = state;
        emit(s, name, WRITE_BINDING, variable->ref.slot, 0, 0, 0);
        return;
    }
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
    if (state->clauses) return pull_clauses(s, site, state, empty);
    Node *generator = state->expression;
    Label *pull = label(), *evaluate = label(), *done = label();
    Label *filtered = generator->c ? label() : NULL;
    bind_label(s, pull);
    jump(s, site, IF_FALSE, state->active.slot, empty);
    charge_work(s, site);
    Ref item, more;
    if (state->table) {
        Ref found = reference(slots(s, site, 1), BOOL);
        emit(s, state->source_name, READ_BINDING, 0, state->source.slot, 0, 0);
        emit(s, site, TABLE_STEP, found.slot, state->source.slot, state->index.slot, 0);
        Label *present = label();
        jump(s, site, IF_TRUE, found.slot, present);
        emit(s, site, CONSTANT, state->active.slot, 0, 0, 0);
        jump(s, site, JUMP, 0, empty);
        bind_label(s, present);
        if (state->table == 3) {
            Ref key = table_projection(s, site, state->source, state->index.slot, false);
            Ref value = table_projection(s, site, state->source, state->index.slot, true);
            Record *pair = record(state->item);
            item = reference(slots(s, site, pair->slots), state->item);
            emit(s, site, COPY, item.slot + pair->fields[0].offset, key.slot, 0, key.type);
            emit(s, site, COPY, item.slot + pair->fields[1].offset, value.slot, 0, value.type);
        } else item = table_projection(s, site, state->source, state->index.slot, state->table == 2);
        more = constant(s, site, BOOL, 1);
    } else if (state->upstream) {
        if (state->upstream->borrowed) error(site, "a stored generator is already borrowed for iteration");
        Label *drained = label();
        item = local_slot(s, site, pull_generator(s, site, state->upstream, drained));
        more = constant(s, site, BOOL, 1);
        jump(s, site, JUMP, 0, evaluate);
        bind_label(s, drained);
        emit(s, site, CONSTANT, state->active.slot, 0, 0, 0);
        jump(s, site, JUMP, 0, empty);
    } else {
        if (row_record(state->source.type)) {
            emit(s, state->source_name, READ_BINDING, 0, state->source.slot, 0, 0);
            item = row_get(s, site, state->source, state->index.slot, 0, false);
        } else if (state->source.type) {
            item = reference(slots(s, site, 1), state->item);
            emit(s, state->source_name, READ_BINDING, 0, state->source.slot, 0, 0);
            emit(s, site, GET, item.slot, state->source.slot, state->index.slot, list_info(state->source.type));
        } else item = local_slot(s, site, reference(state->index.slot, state->item));
        more = compare(s, site, NE, state->index, state->end);
        jump(s, site, IF_FALSE, more.slot, evaluate);
        Ref one = constant(s, site, state->index.type, 1);
        emit(s, site, MATH, state->index.slot, state->index.slot, one.slot, state->index.type | (ADD << 8));
    }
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

static void yielding_body(Node *n, unsigned depth) {
    for (; n; n = n->next) {
        if (depth > MAX_DEPTH) error(n->token, "generator function too deeply nested");
        switch (n->kind) {
        case THREAD_SCOPE: case TRANSACTION_BODY: case PARALLEL_LOOP: case SPAWN: case AWAIT:
        case GOTO: case GOTO_LABEL: case BECOME: case ATOMIC_DECL:
            unsupported(n->token, "this statement inside a generator function driven by a for loop");
        case LAMBDA: continue;
        default: break;
        }
        yielding_body(n->a, depth + 1);
        yielding_body(n->b, depth + 1);
        yielding_body(n->c, depth + 1);
        yielding_body(n->d, depth + 1);
    }
}

Function *yielding_function(Check *s, Node *call) {
    if (call->kind == METHOD) {
        Record *r = record(stored_type(s, call->a));
        if (!r && call->a->kind == CALL && call->a->a->kind == IDENT && !lookup(s, call->a->a->token, false))
            r = find_record(s->module, call->a->a->token);
        if (r && r->view_of) r = r->view_of;
        Function *f = r && !generic_record(r) ? find_method(r, call->name) : NULL;
        return f && f->yields && instance_method(f) && !f->member && !updates_receiver(f) ? f : NULL;
    }
    if (call->kind != CALL || call->a->kind != IDENT) return NULL;
    if (lookup(s, call->a->token, false)) return NULL;
    Function *f = resolve(s->module, call->a->token);
    for (Import *i = s->module->imports; !f && i; i = i->next) {
        if (i->qualified || !i->module || !is(call->a->token, i->alias->text)) continue;
        f = resolve_public(i->module, call->a->token);
        if (f && f->yields) use_import(s, i);
    }
    if (!f || !f->yields || f->receiver || f->member || f->test || f->implicit) return NULL;
    return f;
}

bool iterate_yielding_call(Check *s, Node *n) {
    Function *f = yielding_function(s, n->b);
    if (!f) return false;
    if (n->alignment || n->unroll || n->peel || n->interleave || n->bound || n->invariants ||
        (s->switching && s->switching->b == n))
        unsupported(n->token, "loop directives or bounds on a loop over a generator function");
    YieldLoop y = {.loop = n};
    drive_generator(s, n->b, f, &y);
    return true;
}

static Check generator_call(Check *s, Node *call, Function *f) {
    Ref args[MAX_ARGS];
    int count = 0;
    if (call->kind == METHOD) {
        Ref self = value(s, call->a, UNKNOWN);
        Record *r = record(self.type);
        if (r && r->view_of) r = r->view_of;
        if (linear(self.type) || r != f->receiver)
            unsupported(call->name, "this receiver for a generator method");
        args[count++] = self;
    }
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->name || arg->a->kind == SPREAD) unsupported(arg->token, "named or spread arguments to a generator function");
        if (count == f->count) error(arg->token, "'%s' takes %d argument%s", f->name->text, f->count, f->count == 1 ? "" : "s");
        Param *param = &f->params[count];
        if (param->reference || param->atomic || param->value || param->shape || param->rest)
            unsupported(param->name, "this generator function parameter");
        Ref v = value(s, arg->a, param->type);
        if (linear(v.type) || pointer_type(v.type)) unsupported(arg->token, "passing a linear value or pointer to a generator function");
        args[count++] = param->type ? convert(s, arg->token, v, param->type, false) : v;
    }
    if (count != f->count) error(call->token, "'%s' takes %d argument%s", f->name->text, f->count, f->count == 1 ? "" : "s");
    Check g = *s;
    g.module = f->module;
    g.vars = g.parameters = g.receiver = NULL;
    g.paused_result = NULL;
    g.loop = NULL;
    g.jumps = NULL;
    g.jump_region = NULL;
    g.switching = NULL;
    g.virtual_self = 0;
    g.bindings = (TypeBindings){0};
    g.paused_caller = NULL;
    g.paused_function = NULL;
    g.paused_end = NULL;
    g.inline_end = NULL;
    g.driving = NULL;
    for (int i = 0; i < count; ++i) {
        Ref binding = local_slot(&g, f->params[i].name, args[i]);
        Variable *var = declare(&g, f->params[i].name, binding, true);
        var->parameter = true;
    }
    g.parameters = g.vars;
    if (call->kind == METHOD) {
        g.receiver = lookup(&g, f->params[0].name, false);
        bind_fields(&g, f);
    }
    return g;
}

static void limited_generator(Function *f) {
    if (f->scheme || f->contracts || f->rest || f->keywords || f->heap || f->stack || f->recursion)
        unsupported(f->name, "a generic, constrained or limited generator function driven by a for loop");
}

void drive_generator(Check *s, Node *call, Function *f, YieldLoop *y) {
    Token *site = call->token;
    limited_generator(f);
    for (YieldLoop *at = s->yielding; at; at = at->outer)
        if (at->function == f) unsupported(site, "a generator function that drives itself recursively");
    yielding_body(f->body, 0);
    f->driven = true;
    Check g = generator_call(s, call, f);
    if (!y->caller) y->caller = s;
    y->function = f;
    y->end = label();
    y->guards = s->guards;
    if (!y->exit) y->exit = y->end;
    y->outer = s->yielding;
    y->generator = &g;
    g.yielding = y;
    statement(&g, f->body);
    leave(&g, NULL);
    s->write_clock = g.write_clock;
    bind_label(s, y->end);
}

static void paused_body(Node *n, unsigned depth);

typedef struct InlinedCall {
    Function *function;
    struct InlinedCall *outer;
    struct Guard *guards;
    Ref result;
    Type declared;
    bool typed;
} InlinedCall;

Function *binding_function(Check *s) {
    return s->inlined ? s->inlined->function : s->instance->function;
}

static Function *plain_callee(Check *s, Node *call) {
    if (call->kind != CALL || call->a->kind != IDENT || lookup(s, call->a->token, false)) return NULL;
    Function *f = resolve(s->module, call->a->token);
    for (Import *i = s->module->imports; !f && i; i = i->next)
        if (!i->qualified && i->module && is(call->a->token, i->alias->text)) f = resolve_public(i->module, call->a->token);
    if (!f || f->receiver || f->member || f->test || f->implicit || f->yields || !f->body) return NULL;
    return f;
}

static bool reaches_abort(Check *s, Function *f, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == PERFORM && aborting_operation(s, n->name)) return true;
        if (n->kind == CALL && depth < 64) {
            Check scope = *s;
            scope.vars = NULL;
            scope.module = f->module;
            Function *callee = plain_callee(&scope, n);
            if (callee && callee != f && reaches_abort(s, callee, callee->body, depth + 8)) return true;
        }
        if (reaches_abort(s, f, n->a, depth + 1) || reaches_abort(s, f, n->b, depth + 1) ||
            reaches_abort(s, f, n->c, depth + 1) || reaches_abort(s, f, n->d, depth + 1))
            return true;
    }
    return false;
}

static Check generator_call(Check *s, Node *call, Function *f);

static bool inline_aborting(Check *s, Node *call, Function *f, Ref *result) {
    if (!f || !aborts_here(s) || !reaches_abort(s, f, f->body, 0)) return false;
    for (InlinedCall *at = s->inlined; at; at = at->outer)
        if (at->function == f) unsupported(call->token, "a recursive call reaching a handler arm that may not resume");
    if (f->scheme || f->contracts || f->rest || f->keywords || f->heap || f->stack || f->recursion || f->count > MAX_ARGS)
        unsupported(f->name, "a generic, constrained or limited function reaching a handler arm that may not resume");
    for (int i = 0; i < f->count; ++i)
        if (!f->params[i].type) unsupported(f->params[i].name, "an untyped parameter of a function reaching a handler arm that may not resume");
    f->driven = f->inlined = true;
    Check g = generator_call(s, call, f);
    InlinedCall here = {.function = f, .outer = s->inlined, .guards = s->guards, .declared = f->result};
    g.inlined = &here;
    g.inline_end = label();
    g.yielding = NULL;
    g.resumable = NULL;
    statement(&g, f->body);
    leave(&g, NULL);
    s->write_clock = g.write_clock;
    bind_label(s, g.inline_end);
    if (result) *result = here.typed ? here.result : reference(0, VOID);
    return true;
}

bool inline_aborting_call(Check *s, Node *call) {
    if (!s->program->contexts || call->kind != CALL) return false;
    return inline_aborting(s, call, plain_callee(s, call), NULL);
}

bool inline_aborting_value(Check *s, Node *call, Function *f, Ref *result) {
    if (!s->program->contexts || call->kind != CALL || f->receiver || f->member || f->test || f->implicit || f->yields ||
        !f->body)
        return false;
    return inline_aborting(s, call, f, result);
}

bool inline_return(Check *s, Node *n) {
    if (n->kind == BECOME) unsupported(n->token, "become inside a function reaching a handler arm that may not resume");
    InlinedCall *here = s->inlined;
    if (n->a) {
        Type want = here->typed ? here->result.type : here->declared ? here->declared : UNKNOWN;
        Ref v = value(s, n->a, want);
        if (linear(v.type) || pointer_type(v.type))
            unsupported(n->token, "returning a linear value or pointer from a function reaching a handler arm that may not resume");
        if (want) v = convert(s, n->token, v, want, false);
        if (!here->typed) {
            here->result = reference(slots(s, n->token, value_slots(v.type)), v.type);
            here->typed = true;
        }
        emit(s, n->token, COPY, here->result.slot, v.slot, 0, v.type);
    }
    for (Variable *v = s->vars; v; v = v->next)
        if (linear(v->ref.type)) emit(s, n->token, END_BINDING, v->ref.slot, 0, 0, 0);
    leave_guards(s, n->token, s->inlined->guards);
    jump(s, n->token, JUMP, 0, s->inline_end);
    return true;
}
static Token *named_token(Token *site, const char *text);

static Function *called_generator(Module *m, Function *at, Node *call) {
    if (!call->a) return NULL;
    if (call->kind == METHOD && at->receiver && call->a->kind == IDENT && is(call->a->token, "this")) {
        Function *f = declared_method(at->receiver, call->name);
        return f && f->receiver == at->receiver ? f : NULL;
    }
    if (call->kind != CALL || call->a->kind != IDENT) return NULL;
    Function *f = resolve(m, call->a->token);
    for (Import *i = m->imports; !f && i; i = i->next)
        if (!i->qualified && i->module && is(call->a->token, i->alias->text)) f = resolve_public(i->module, call->a->token);
    return f && !f->receiver && !f->member && !f->test && !f->implicit ? f : NULL;
}

static bool calls_generator(Module *m, Function *at, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == EVAL && n->a && (n->a->kind == CALL || n->a->kind == METHOD)) {
            Function *f = called_generator(m, at, n->a);
            if (f && f->yields) return true;
        }
        if (calls_generator(m, at, n->a, depth + 1) || calls_generator(m, at, n->b, depth + 1) ||
            calls_generator(m, at, n->c, depth + 1) || calls_generator(m, at, n->d, depth + 1))
            return true;
    }
    return false;
}

void propagate_yields(Program *program) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (Module *m = program->modules; m; m = m->next)
            for (Function *f = m->functions; f; f = f->next) {
                if (f->yields || f->test || f->implicit || !f->body) continue;
                if (calls_generator(m, f, f->body, 0)) f->yields = changed = true;
            }
    }
}

static int saved_cells(Type type);
static bool saved_type(Type type);

static unsigned frame_mark(Check *s);
static void frame_release(Check *s, unsigned mark);

static const void *inlined_step;
static unsigned inlined;
static unsigned paused_values, resumes;

void reset_pauses(void) {
    inlined_step = NULL;
    inlined = paused_values = resumes = 0;
}

static bool paused_recursion(Check *s, Token *site, Function *f) {
    unsigned depth = f == s->instance->function->resumable;
    for (Check *at = s; at; at = at->paused_caller) depth += at->paused_function == f;
    if (!depth) return true;
    if (!f->recursion || !s->resumable || !s->instance->function->resumable->started)
        unsupported(site, "a function that pauses and calls itself without a recursion(n) limit");
    if (inlined_step != s->resumable) {
        inlined_step = s->resumable;
        inlined = 0;
    }
    if (depth < f->depth_limit) {
        if (++inlined > 128) unsupported(site, "a function that pauses and calls itself more than 128 times in one started function");
        return true;
    }
    Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
    fail->reasons = 1u << P_DEPTH;
    fallible(s, fail, PANIC);
    return false;
}

static uint8_t paused_region(Check *s, Function *f) {
    Instance *i = s->instance;
    if (!explicit_result(f)) return s->paused_region;
    if (i->paused_region_count == 255) unsupported(f->name, "more than 255 calls of functions that pause and declare their result in one started function");
    if (!i->paused_regions) i->paused_regions = allocate(255 * sizeof(PausedRegion));
    i->paused_regions[i->paused_region_count++] =
        (PausedRegion){.function = f, .entry_handled = s->handled, .parent = s->paused_region};
    return (uint8_t)i->paused_region_count;
}

static void limited_pausing(Function *f) {
    if (f->scheme || f->rest || f->keywords || f->heap || f->stack)
        unsupported(f->name, "a generic or limited function that pauses");
}

Function *pausing_method(Check *s, Node *call) {
    if (call->kind != METHOD || !s->resumable || !s->instance->function->resumable->started) return NULL;
    Record *r = record(stored_type(s, call->a));
    if (r && r->view_of) r = r->view_of;
    Function *f = r && !generic_record(r) ? find_method(r, call->name) : NULL;
    return f && f->pauses && instance_method(f) && !f->member && !updates_receiver(f) ? f : NULL;
}

bool pausable_call(Check *s, Node *call) {
    if (call->kind != CALL && call->kind != METHOD) return false;
    if (!s->yielding && !s->resumable) {
        if (call->kind == CALL && yielding_function(s, call) && !operation_handled(s, named_token(call->token, "Yield")))
            error(call->token, "calling a generator function as a statement runs nothing; loop over it or store it");
        return false;
    }
    Function *f = yielding_function(s, call);
    if (!f && s->resumable && s->instance->function->resumable->started) {
        Function *helper = called_generator(s->module, s->instance->function->resumable, call);
        if (helper && helper->pauses && call->kind == CALL && !lookup(s, call->a->token, false)) f = helper;
        if (!f) f = pausing_method(s, call);
    }
    if (!f) return false;
    if (s->yielding) {
        YieldLoop *outer = s->yielding, y = *outer;
        y.end = NULL;
        drive_generator(s, call, f, &y);
        outer->item = y.item;
        outer->typed = y.typed;
        return true;
    }
    Token *site = call->token;
    bool started = s->resumable && s->instance->function->resumable->started;
    if (started && f->pauses) {
        limited_pausing(f);
        if (!paused_recursion(s, site, f)) return true;
    } else {
        limited_generator(f);
        if (f == s->instance->function->resumable) unsupported(site, "a stored generator that calls itself");
        for (Check *at = s; at; at = at->paused_caller)
            if (at->paused_function == f) unsupported(site, "a stored generator that calls itself");
    }
    paused_body(f->body, 0);
    f->driven = true;
    unsigned mark = frame_mark(s);
    Check g = generator_call(s, call, f);
    g.resumable = s->resumable;
    g.paused_caller = s;
    g.paused_function = f;
    g.paused_region = started && f->pauses ? paused_region(s, f) : s->paused_region;
    g.paused_end = label();
    Ref discarded = {0};
    if (f->pauses) g.paused_result = &discarded;
    if (started && f->pauses && f->contracts) {
        check_preconditions(&g, f, NULL);
        check_preconditions(&g, f, site);
    }
    bool ended = statement(&g, f->body);
    if (started && f->pauses && !ended) check_function_postconditions(&g, f, reference(0, VOID));
    leave(&g, NULL);
    s->write_clock = g.write_clock;
    bind_label(s, g.paused_end);
    if (started) frame_release(s, mark);
    return true;
}

static Ref paused_value(Check *s, Token *site, Ref v);

Ref pausing_value(Check *s, Node *call, Function *f) {
    Token *site = call->token;
    limited_pausing(f);
    if (!paused_recursion(s, site, f)) {
        if (!f->result || !saved_cells(f->result))
            unsupported(site, "a function that pauses, calls itself and returns a value without a declared result type");
        Ref none = reference(slots(s, site, value_slots(f->result)), f->result);
        Record *r = saved_type(f->result) ? NULL : record(f->result);
        for (int k = 0; k < (r ? r->slots : 1); ++k) {
            Type type = r ? r->flat[k] : f->result;
            emit(s, site, COPY, none.slot + k, constant(s, site, type, 0).slot, 0, type);
        }
        return none;
    }
    paused_body(f->body, 0);
    f->driven = true;
    Ref result = {0};
    if (f->result) {
        if (!saved_cells(f->result))
            unsupported(site, "a function that pauses and returns a value other than a number, a bool or a record of them");
        result = reference(slots(s, site, value_slots(f->result)), f->result);
    }
    unsigned mark = frame_mark(s);
    Check g = generator_call(s, call, f);
    g.resumable = s->resumable;
    g.paused_caller = s;
    g.paused_function = f;
    g.paused_region = paused_region(s, f);
    g.paused_end = label();
    g.paused_result = &result;
    if (f->contracts) {
        check_preconditions(&g, f, NULL);
        check_preconditions(&g, f, site);
    }
    bool exits = statement(&g, f->body);
    leave(&g, NULL);
    frame_release(s, mark);
    if (!exits || !result.type) error(f->name, "every path of '%s' must return a value, since it pauses and is used as one", f->name->text);
    s->write_clock = g.write_clock;
    bind_label(s, g.paused_end);
    return paused_value(s, site, result);
}

Ref yield_to_loop(Check *g, Node *n) {
    YieldLoop *y = g->yielding;
    Token *site = n->name;
    if (!n->b || n->b->next) error(site, "a generator yields exactly one value");
    if (n->b->name || n->b->a->kind == SPREAD) unsupported(n->b->token, "a named or spread yield");
    for (Variable *v = g->vars; v; v = v->next)
        if (linear(v->ref.type)) unsupported(site, "a generator that holds a linear value across a yield");
    Ref item = value(g, n->b->a, y->typed ? y->item : UNKNOWN);
    if (linear(item.type)) unsupported(site, "yielding a linear value");
    if (y->typed) item = convert(g, site, item, y->item, false);
    else {
        y->item = item.type;
        y->typed = true;
    }
    Check *s = y->caller;
    Node *each = y->loop;
    if (g->write_clock > s->write_clock) s->write_clock = g->write_clock;
    Loop loop = {.step = label(), .end = y->exit, .node = each, .outer = s->loop,
                 .scope = s->vars, .entry_clock = s->write_clock, .driven = true};
    s->loop = &loop;
    if (y->each) {
        y->each(s, y, item);
        leave(s, loop.scope);
        bind_label(s, loop.step);
        s->loop = loop.outer;
        g->write_clock = s->write_clock;
        return reference(0, VOID);
    }
    Record *row = each->a ? record(item.type) : NULL;
    if (each->a && (!row || !row->tuple)) error(each->token, "multiple loop variables require a generator of tuples");
    if (row) {
        int count = 1;
        for (Node *extra = each->a; extra; extra = extra->next) ++count;
        if (count != row->count) error(each->a->token, "expected %d loop variables for this tuple", row->count);
        Node *extra = each->a;
        for (int j = 0; j < count; ++j) {
            Token *name = j ? extra->token : each->name;
            if (j) extra = extra->next;
            if (is(name, "_")) continue;
            Ref field = field_ref(item, row->fields[j]);
            declare(s, name, local_slot(s, name, field), false)->parameter = true;
        }
    } else if (!is(each->name, "_")) {
        declare(s, each->name, local_slot(s, each->name, item), false)->parameter = true;
    }
    y->driven_outer = s->driving;
    s->driving = y;
    statement(s, each->d);
    s->driving = y->driven_outer;
    leave(s, loop.scope);
    bind_label(s, loop.step);
    if (loop.motion) unsupported(each->token, "hoisting out of a loop over a generator function");
    finish_text_view_loop(&loop);
    s->loop = loop.outer;
    g->write_clock = s->write_clock;
    return reference(0, VOID);
}

bool generator_return(Check *s, Node *n) {
    if (n->kind == BECOME || n->a) error(n->token, "a generator function driven by a for loop returns no value");
    for (Variable *v = s->vars; v; v = v->next)
        if (linear(v->ref.type)) emit(s, n->token, END_BINDING, v->ref.slot, 0, 0, 0);
    leave_guards(s, n->token, s->yielding->guards);
    jump(s, n->token, JUMP, 0, s->yielding->end);
    return true;
}

enum { FRAME_FIELDS = 64, FRAME_STATE = 0, FRAME_ITEM = 1, FRAME_PARAMS = 2, MAX_RESUMES = 256 };

typedef struct Resumable {
    Variable *frame;
    Label *dispatch, *start;
    Label *resume[MAX_RESUMES];
    unsigned count;
    int fields[FRAME_FIELDS];
    unsigned used;
} Resumable;

static Token *named_token(Token *site, const char *text) {
    Token *name = allocate(sizeof(Token));
    *name = *site;
    name->kind = NAME;
    name->text = (char *)text;
    name->length = (uint32_t)strlen(text);
    return name;
}

static int param_cell(Function *f, int i);

enum { PAUSED_RESULT_CELLS = 4 };

static unsigned frame_need(Function *f, Node *n, unsigned depth) {
    unsigned need = 0;
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == ASSIGN) need += 2;
        if (n->kind == EACH) need += 3;
        if (n->kind == PERFORM) need += 2;
        if (n->kind == PERFORM && n->b && n->b->a && n->b->a->kind == CALL) {
            unsigned args = 0;
            for (Node *arg = n->b->a->b; arg; arg = arg->next) ++args;
            need += args;
        }
        if (n->kind == CALL || n->kind == METHOD) {
            Function *helper = called_generator(f->module, f, n);
            if (!helper && n->kind == METHOD && depth < 16) {
                unsigned most = 0;
                for (Record *r = f->module->records; r; r = r->next) {
                    Function *method = declared_method(r, n->name);
                    if (!method || method == f || !(method->yields || method->pauses) || !method->body) continue;
                    unsigned size = (unsigned)(param_cell(method, method->count) - FRAME_PARAMS) + (unsigned)method->count +
                                    frame_need(method, method->body, depth + 1) + method->kept_cells +
                                    (method->pauses ? 2 * PAUSED_RESULT_CELLS : 0) + (method->yields ? FRAME_PARAMS + 2 : 0);
                    if (size > most) most = size;
                }
                need += most;
            }
            if (helper && (helper->yields || helper->pauses) && helper != f && depth < 16)
                need += (unsigned)(param_cell(helper, helper->count) - FRAME_PARAMS) + (unsigned)helper->count +
                        frame_need(helper, helper->body, depth + 1) + helper->kept_cells + (helper->pauses ? 2 * PAUSED_RESULT_CELLS : 0) +
                        (helper->yields ? FRAME_PARAMS + 2 : 0);
            else if (helper && helper == f && f->pauses && f->recursion && depth < 16)
                need += f->depth_limit * ((unsigned)(param_cell(f, f->count) - FRAME_PARAMS) + (unsigned)f->count +
                                          frame_need(f, f->body, 16) + 2 * PAUSED_RESULT_CELLS);
        }
        need += frame_need(f, n->a, depth + 1) + frame_need(f, n->b, depth + 1) +
                frame_need(f, n->c, depth + 1) + frame_need(f, n->d, depth + 1);
    }
    return need;
}

static Record *frame_record(Function *f) {
    if (f->frame) return f->frame;
    unsigned cells = (unsigned)param_cell(f, f->count) + frame_need(f, f->body, 0) + f->kept_cells + 2;
    if (cells > FRAME_FIELDS) cells = FRAME_FIELDS;
    Token *site = f->name;
    Record *frame = f->frame = new_record(NULL, named_token(site, format("%s generator", f->name->text)));
    frame->generator = f;
    frame->fields = allocate(cells * sizeof(Field));
    for (unsigned j = 0; j < cells; ++j)
        frame->fields[j] = (Field){.name = named_token(site, format("cell%d", j)), .type = I64};
    frame->count = (int)cells;
    frame->defined = true;
    value_slots(frame->type);
    return frame;
}

static bool frame_param(Function *f, int i);
static Function *generator_step(Function *f);

static bool only_yields(Function *f, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == PERFORM && !is(n->name, "Yield")) return false;
        if (n->kind == EVAL && n->a && (n->a->kind == CALL || n->a->kind == METHOD)) {
            Function *helper = called_generator(f->module, f, n->a);
            if (helper && helper->yields && helper != f && (depth >= 16 || !only_yields(helper, helper->body, depth + 1)))
                return false;
        }
        if (!only_yields(f, n->a, depth + 1) || !only_yields(f, n->b, depth + 1) ||
            !only_yields(f, n->c, depth + 1) || !only_yields(f, n->d, depth + 1))
            return false;
    }
    return true;
}

static bool held_param(Function *f, int i) {
    Type type = f->params[i].type;
    if ((!i && f->receiver && instance_method(f)) || !type || f->params[i].reference) return false;
    if (pointer_type(type))
        return !(type & INDEX_POINTER) && !(type & OPTIONAL_POINTER) && !pool_pointer(type) && !linked_pointer(type);
    return string(type) || (type & LIST);
}

void prepare_generator(Program *program, Function *f, int depth) {
    if (f->yield_typed || program->contexts || f->scheme || f->contracts || f->rest || f->keywords || f->heap ||
        f->stack || f->recursion)
        return;
    for (int i = 0; i < f->count; ++i)
        if (!f->params[i].type || (!frame_param(f, i) && !held_param(f, i))) return;
    if (!only_yields(f, f->body, 0)) return;
    paused_body(f->body, 0);
    f->driven = true;
    Function *step = generator_step(f);
    Type types[MAX_ARGS];
    for (int j = 0; j < step->count && j < MAX_ARGS; ++j) types[j] = step->params[j].type;
    specialize(program, step, types, depth);
}

static Record *value_record(Function *f) {
    Record *frame = frame_record(f);
    if (f->frame_value) return f->frame_value;
    int held = 0;
    for (int i = 0; i < f->count; ++i) held += held_param(f, i);
    if (!held) return f->frame_value = frame;
    Record *r = f->frame_value = new_record(NULL, named_token(f->name, format("%s generator value", f->name->text)));
    r->generator = f;
    r->fields = allocate((size_t)(frame->count + held) * sizeof(Field));
    memcpy(r->fields, frame->fields, (size_t)frame->count * sizeof(Field));
    r->count = frame->count;
    for (int i = 0; i < f->count; ++i)
        if (held_param(f, i)) r->fields[r->count++] = (Field){.name = f->params[i].name, .type = f->params[i].type};
    r->defined = true;
    value_slots(r->type);
    return r;
}

static Field *held_field(Function *f, int i) {
    Record *r = value_record(f);
    for (int j = frame_record(f)->count; j < r->count; ++j)
        if (r->fields[j].name == f->params[i].name) return &r->fields[j];
    return NULL;
}

Type generator_type(Function *f) {
    return value_record(f)->type;
}

Function *generator_of(Type type) {
    Record *r = pointer_type(type) ? NULL : record(type);
    return r ? r->generator : NULL;
}

static bool saved_type(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static int saved_cells(Type type) {
    if (saved_type(type)) return 1;
    Record *r = pointer_type(type) ? NULL : record(type);
    if (r && r->callable && !r->count && value_slots(type) == 1) return 1;
    if (!r || r->tag_type || (r->callable && !r->count) || r->view_of || linear(type)) return 0;
    int count = value_slots(type);
    if (!r->flat) return 0;
    for (int k = 0; k < r->slots; ++k)
        if (!saved_type(r->flat[k])) return 0;
    return count;
}

static Type param_type(Function *f, int i) {
    Type type = f->params[i].type;
    if (!i && f->receiver && instance_method(f)) type = f->receiver->type;
    return type;
}

static bool frame_param(Function *f, int i) {
    Type type = param_type(f, i);
    return type && saved_cells(type) > 0;
}

static void copy_cells(Check *s, Token *site, int dst, Ref v) {
    Record *r = saved_type(v.type) ? NULL : record(v.type);
    if (!r) {
        emit(s, site, COPY, dst, v.slot, 0, v.type);
        return;
    }
    for (int k = 0; k < r->slots; ++k) emit(s, site, COPY, dst + k, v.slot + k, 0, r->flat[k]);
}

static int param_cell(Function *f, int i) {
    int at = FRAME_PARAMS;
    for (int j = 0; j < i; ++j)
        if (frame_param(f, j)) at += saved_cells(param_type(f, j));
    return at;
}

static Function *generator_step(Function *f) {
    if (f->step) return f->step;
    Function *step = allocate(sizeof(Function));
    step->name = named_token(f->name, format("%s.next", f->name->text));
    step->module = f->module;
    step->start = f->start;
    step->end = f->end;
    step->body = f->body;
    step->params = allocate((size_t)(f->count + 1) * sizeof(Param));
    step->params[0] = (Param){.name = named_token(f->name, "generator frame"),
                              .type = POINTER_TYPE | frame_record(f)->type};
    step->count = 1;
    for (int i = 0; i < f->count; ++i)
        if (!frame_param(f, i)) step->params[step->count++] = f->params[i];
    step->resumable = f;
    f->step = step;
    return step;
}

static void paused_body(Node *n, unsigned depth) {
    for (; n; n = n->next) {
        if (depth > MAX_DEPTH) error(n->token, "generator function too deeply nested");
        switch (n->kind) {
        case THREAD_SCOPE: case TRANSACTION_BODY: case PARALLEL_LOOP: case SPAWN: case AWAIT:
        case GOTO: case GOTO_LABEL: case BECOME: case ATOMIC_DECL: case HOIST:
            unsupported(n->token, "this statement inside a stored generator");
        case EACH:
            if ((n->b->kind != RANGE && n->b->kind != IDENT && n->b->kind != CALL && n->b->kind != METHOD) || n->a)
                unsupported(n->token, "a loop other than a counted range, a named list or a generator call inside a stored generator");
            break;
        case WHILE: case FOR: break;
        case LAMBDA: continue;
        default: break;
        }
        paused_body(n->a, depth + 1);
        paused_body(n->b, depth + 1);
        paused_body(n->c, depth + 1);
        paused_body(n->d, depth + 1);
    }
}

static Ref frame_load(Check *s, Token *site, int field, Type type) {
    Resumable *r = s->resumable;
    Ref v = reference(slots(s, site, 1), type);
    emit(s, site, POINTER_LOAD, v.slot, r->frame->ref.slot, 0, (uint64_t)field);
    return v;
}

static void frame_store(Check *s, Token *site, int field, Ref value) {
    emit(s, site, POINTER_STORE, 0, s->resumable->frame->ref.slot, value.slot, (uint64_t)field);
}

void resumable_start(Check *s, Function *step) {
    Function *f = step->resumable;
    Resumable *r = allocate(sizeof(Resumable));
    r->frame = lookup(s, step->params[0].name, false);
    r->dispatch = label();
    r->start = label();
    r->used = (unsigned)param_cell(f, f->count);
    if (f->item_cells && r->used < (unsigned)(f->item_at + f->item_cells)) r->used = (unsigned)(f->item_at + f->item_cells);
    for (unsigned j = 0; j < r->used; ++j) r->fields[j] = -1;
    s->resumable = r;
    jump(s, f->name, JUMP, 0, r->dispatch);
    bind_label(s, r->start);
    for (int i = 0; i < f->count; ++i) {
        if (!frame_param(f, i)) continue;
        Type type = param_type(f, i);
        int cells = saved_cells(type), at = param_cell(f, i);
        Ref v = reference(slots(s, f->params[i].name, cells), type);
        for (int k = 0; k < cells; ++k) {
            emit(s, f->params[i].name, POINTER_LOAD, v.slot + k, r->frame->ref.slot, 0, (uint64_t)(at + k));
            r->fields[at + k] = v.slot + k;
        }
        Variable *var = declare(s, f->params[i].name, v, true);
        var->parameter = true;
    }
    if (f->receiver && instance_method(f)) {
        s->receiver = lookup(s, f->params[0].name, false);
        bind_fields(s, f);
    }
    if (f->started && f->contracts) {
        s->parameters = s->vars;
        check_preconditions(s, f, NULL);
        check_preconditions(s, f, f->name);
    }
}

static const uint64_t FRAME_ABORTED = UINT64_MAX - 1;

bool resumable_abort(Check *s, Token *site, Binding *b, Token *operation) {
    Function *f = s->instance->function->resumable;
    unsigned j = 0;
    while (j < 8 && f->abort_bindings[j] && f->abort_bindings[j] != b) ++j;
    if (j == 8) unsupported(site, "a stored generator stopped by this many handler arms that may not resume");
    f->abort_bindings[j] = b;
    f->abort_operations[j] = operation;
    for (Check *c = s; c; c = c->paused_caller)
        for (Variable *v = c->vars; v; v = v->next)
            if (linear(v->ref.type)) emit(s, site, END_BINDING, v->ref.slot, 0, 0, 0);
    frame_store(s, site, FRAME_STATE, constant(s, site, I64, FRAME_ABORTED - j));
    emit(s, site, FINISH, 0, 0, 0, VOID);
    return true;
}

enum { CONT_STEP = 0, CONT_OP = 1, CONT_VALUE = 2, CONT_ARG = 3, STARTED_CONTEXT = 256 };
static const int64_t RECORD_RESUME = INT64_C(1) << 40;
enum { RESUME_CELLS = 6 };

static int continuation_slot(Program *p, unsigned which);

static int arm_cells(Type type) {
    if (!type || integer(type) || unqualified(type) == BOOL) return 1;
    Record *r = pointer_type(type) ? NULL : record(type);
    if (!r || r->tag_type || r->callable || r->view_of || r->generator || linear(type)) return 0;
    int count = value_slots(type);
    if (!r->flat) return 0;
    for (int k = 0; k < r->slots; ++k)
        if (!integer(r->flat[k]) && unqualified(r->flat[k]) != BOOL) return 0;
    return count;
}

static int arm_cell(Function *arm, int i) {
    int at = 0;
    for (int j = 0; j < i; ++j) at += arm_cells(arm->params[j].type) ? arm_cells(arm->params[j].type) : 1;
    return at;
}

static Ref cell_word(Check *s, Token *site, Ref v) {
    if (unqualified(v.type) != BOOL) return convert(s, site, v, I64, false);
    Ref word = reference(slots(s, site, 1), I64);
    Label *clear = label();
    emit(s, site, CONSTANT, word.slot, 0, 0, 0);
    jump(s, site, IF_FALSE, v.slot, clear);
    emit(s, site, CONSTANT, word.slot, 0, 0, 1);
    bind_label(s, clear);
    return word;
}

static Ref stored_word(Check *s, Token *site, Ref cell, Type type) {
    if (!integer(type) || !integer(cell.type) || type_concrete_subtype(cell.type, type)) return convert(s, site, cell, type, true);
    int dst = slots(s, site, 1);
    emit(s, site, CONVERT, dst, cell.slot, 0, cell.type | ((type | WRAP) << 8));
    return reference(dst, type);
}

static void cell_value(Check *s, Token *site, Ref cell, Type type, int dst) {
    if (unqualified(type) == BOOL) {
        emit(s, site, COMPARE, dst, cell.slot, constant(s, site, I64, 0).slot, I64 | (NE << 8));
        return;
    }
    emit(s, site, COPY, dst, stored_word(s, site, cell, type).slot, 0, type);
}

static bool started_step(Check *s) {
    return s->resumable && s->instance->function->resumable && s->instance->function->resumable->started;
}

static const char *step_kind(Check *s) {
    return started_step(s) ? "a task" : "a stored generator";
}

static void finish_frame(Check *s, Token *site) {
    if (started_step(s) && !s->paused_end)
        frame_store(s, site, continuation_slot(s->program, CONT_VALUE), constant(s, site, I64, 0));
    frame_store(s, site, FRAME_STATE, constant(s, site, I64, UINT64_MAX));
    emit(s, site, FINISH, 0, 0, 0, VOID);
}

void resumable_finish(Check *s, Function *step) {
    Resumable *r = s->resumable;
    Token *site = step->resumable->name;
    if (step->resumable->started) check_function_postconditions(s, step->resumable, reference(0, VOID));
    finish_frame(s, site);
    bind_label(s, r->dispatch);
    Ref state = frame_load(s, site, FRAME_STATE, I64);
    Label *exhausted = label();
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, state.slot, zero.slot, I64 | (LT << 8))->target = exhausted;
    for (unsigned k = 0; k < r->count; ++k) {
        Ref at = constant(s, site, I64, k + 1);
        emit(s, site, IF_COMPARE, 0, state.slot, at.slot, I64 | (EQ << 8))->target = r->resume[k];
    }
    jump(s, site, JUMP, 0, r->start);
    bind_label(s, exhausted);
    emit(s, site, FINISH, 0, 0, 0, VOID);
}

static Ref list_word(Check *s, Token *site, Ref v);

bool resumable_return(Check *s, Node *n) {
    if (n->kind != BECOME && n->a && s->paused_result) {
        Ref *result = s->paused_result;
        Ref v = value(s, n->a, result->type ? result->type : UNKNOWN);
        if (!result->type) {
            if (!saved_cells(v.type))
                unsupported(n->a->token, "a function that pauses and returns a value other than a number, a bool or a record of them");
            *result = reference(slots(s, n->token, value_slots(v.type)), v.type);
        }
        v = convert(s, n->a->token, v, result->type, false);
        if (s->paused_function) check_function_postconditions(s, s->paused_function, v);
        copy_cells(s, n->token, result->slot, v);
        for (Variable *at = s->vars; at; at = at->next)
            if (linear(at->ref.type)) emit(s, n->token, END_BINDING, at->ref.slot, 0, 0, 0);
        if (s->guards) leave_context(s, n->token, true);
        jump(s, n->token, JUMP, 0, s->paused_end);
        return true;
    }
    if (n->kind != BECOME && n->a && started_step(s) && !s->paused_end) {
        Ref v = value(s, n->a, UNKNOWN);
        Program *p = s->program;
        int cells = arm_cells(v.type);
        Record *r = cells && !integer(v.type) && unqualified(v.type) != BOOL ? record(v.type) : NULL;
        if (!cells || (r && (unsigned)cells > p->continuation_args))
            unsupported(n->a->token, "a started function that returns a value other than a number, a bool or a record of them of at most 6 words");
        check_function_postconditions(s, s->instance->function->resumable, v);
        Ref word = r ? constant(s, n->token, I64, (int64_t)r->type) : list_word(s, n->a->token, v);
        for (int k = 0; r && k < cells; ++k)
            frame_store(s, n->token, continuation_slot(p, CONT_ARG + (unsigned)k), cell_word(s, n->token, reference(v.slot + k, r->flat[k])));
        if (r) frame_store(s, n->token, continuation_slot(p, CONT_OP), constant(s, n->token, I64, RECORD_RESUME));
        for (Variable *at = s->vars; at; at = at->next)
            if (linear(at->ref.type)) emit(s, n->token, END_BINDING, at->ref.slot, 0, 0, 0);
        frame_store(s, n->token, FRAME_STATE, constant(s, n->token, I64, UINT64_MAX));
        frame_store(s, n->token, continuation_slot(s->program, CONT_VALUE), word);
        emit(s, n->token, FINISH, 0, 0, 0, VOID);
        s->bare_return = true;
        return true;
    }
    if (n->kind == BECOME || n->a) error(n->token, "a stored generator returns no value");
    if (s->paused_end) {
        if (s->paused_function) check_function_postconditions(s, s->paused_function, reference(0, VOID));
        for (Variable *v = s->vars; v; v = v->next)
            if (linear(v->ref.type)) emit(s, n->token, END_BINDING, v->ref.slot, 0, 0, 0);
        if (s->guards) leave_context(s, n->token, true);
        jump(s, n->token, JUMP, 0, s->paused_end);
        return true;
    }
    if (started_step(s)) check_function_postconditions(s, s->instance->function->resumable, reference(0, VOID));
    finish_frame(s, n->token);
    s->bare_return = true;
    return true;
}

static unsigned frame_limit(Check *s, Function *f) {
    unsigned count = (unsigned)frame_record(f)->count;
    if (!f->started) return count;
    unsigned cells = (unsigned)s->program->continuation->count, reserved = 3 + s->program->continuation_args;
    if (cells < count) count = cells;
    return count > reserved ? count - reserved : 0;
}

enum { FREE_CELL = -2 };

static unsigned frame_mark(Check *s) {
    return s->resumable ? s->resumable->used : 0;
}

static void frame_release(Check *s, unsigned mark) {
    Resumable *r = s->resumable;
    for (unsigned j = mark; r && j < r->used; ++j)
        if (r->fields[j] >= 0) r->fields[j] = FREE_CELL;
}

static int frame_field(Check *s, Token *site, int slot) {
    Resumable *r = s->resumable;
    for (unsigned j = FRAME_PARAMS; j < r->used; ++j)
        if (r->fields[j] == slot) return (int)j;
    for (unsigned j = FRAME_PARAMS; j < r->used; ++j)
        if (r->fields[j] == FREE_CELL) {
            r->fields[j] = slot;
            return (int)j;
        }
    if (r->used >= frame_limit(s, s->instance->function->resumable)) unsupported(site, format("more live locals in %s than its frame holds", step_kind(s)));
    r->fields[r->used] = slot;
    return (int)r->used++;
}

static void resumable_pause(Check *s, Token *site);

Ref resumable_yield(Check *s, Node *n) {
    Resumable *r = s->resumable;
    Function *f = s->instance->function->resumable;
    Token *site = n->name;
    if (!n->b || n->b->next) error(site, "a generator yields exactly one value");
    if (n->b->name || n->b->a->kind == SPREAD) unsupported(n->b->token, "a named or spread yield");
    if (r->count == MAX_RESUMES) unsupported(site, "more yields in a stored generator than its frame holds");
    Ref item = value(s, n->b->a, f->yield_typed ? f->yield_type : UNKNOWN);
    if (f->yield_typed) item = convert(s, site, item, f->yield_type, false);
    else {
        f->yield_type = item.type;
        f->yield_typed = true;
    }
    int width = saved_cells(item.type);
    if (!width) unsupported(site, "a stored generator yielding something other than a number, bool or record of them");
    if (saved_type(item.type)) frame_store(s, site, FRAME_ITEM, item);
    else {
        if (!f->item_cells) {
            if (r->used + (unsigned)width > frame_limit(s, f))
                unsupported(site, format("more live locals in %s than its frame holds", step_kind(s)));
            f->item_at = (short)r->used;
            f->item_cells = (short)width;
            for (int k = 0; k < width; ++k) r->fields[r->used++] = -1;
        }
        for (int k = 0; k < width; ++k)
            emit(s, site, POINTER_STORE, 0, r->frame->ref.slot, item.slot + k, (uint64_t)(f->item_at + k));
    }
    resumable_pause(s, site);
    return reference(0, VOID);
}

static bool names(Node *n, Token *name) {
    if (!n) return false;
    if (n->kind == IDENT && n->token && is(n->token, name->text)) return true;
    return names(n->a, name) || names(n->b, name) || (n->kind == TUPLE && names(n->next, name));
}

static void writes_of(Node *n, Token *name, unsigned *count) {
    for (; n; n = n->next) {
        if ((n->kind == ASSIGN || n->kind == UPDATE) && names(n->a, name)) ++*count;
        else if (n->kind == ADDRESS_OF && names(n->a, name)) *count += 2;
        else if (n->kind != ASSIGN && n->kind != UPDATE && n->kind != IDENT && n->kind != CALL && n->kind != METHOD &&
                 n->kind != FIELD && n->a && n->a->kind == IDENT && is(n->a->token, name->text) &&
                 (n->kind == EACH || n->kind == FOR))
            *count += 2;
        writes_of(n->a, name, count);
        writes_of(n->b, name, count);
        writes_of(n->c, name, count);
        writes_of(n->d, name, count);
    }
}

static Instruction *literal_text(Check *s, int slot) {
    Instruction *found = NULL;
    for (Instruction *i = s->instance->first; i; i = i->next) {
        if (i->dst != slot || i->op == WRITE_BINDING) continue;
        if (found && i->op == TEXT && i->text == found->text && i->imm == found->imm) continue;
        if (found) return NULL;
        if (i->op == TEXT) found = i;
        else if (i->op == COPY && i->a) {
            for (Instruction *j = s->instance->first; j && j != i; j = j->next)
                if (j->dst == i->a) found = j->op == TEXT ? j : NULL;
            if (!found) return NULL;
        } else return NULL;
    }
    return found;
}

static Instruction *kept_literal(Check *s, Check *c, Variable *v) {
    if (!string(v->ref.type) || v->parameter) return NULL;
    Function *f = c->paused_function ? c->paused_function : s->instance->function;
    if (f->resumable && !c->paused_function) f = f->resumable;
    unsigned count = 0;
    writes_of(f->body, v->name, &count);
    return count == 1 ? literal_text(s, v->ref.slot) : NULL;
}

typedef struct {
    Instruction *texts[FRAME_FIELDS];
    int slots[FRAME_FIELDS];
    unsigned count;
} Remade;

static void save_live(Check *s, Check *c, Token *site, int *saved, int *fields, unsigned *count, Remade *remade, unsigned depth) {
    Resumable *r = s->resumable;
    if (depth > 16) unsupported(site, "generators nested this deeply around a pause");
    for (Variable *v = c->vars; v; v = v->next) {
        if (v == r->frame || v->owner || !v->ref.slot || v->ref.slot <= s->instance->arguments) continue;
        int cells = saved_cells(v->ref.type);
        Instruction *text = cells ? NULL : kept_literal(s, c, v);
        if (text) {
            if (remade->count == FRAME_FIELDS) unsupported(v->name, format("more live locals in %s than its frame holds", step_kind(s)));
            remade->texts[remade->count] = text;
            remade->slots[remade->count++] = v->ref.slot;
            continue;
        }
        if (!cells)
            unsupported(v->name, format("%s keeping a value other than a number, bool, record of them or text from a literal that is not reassigned, across %s", step_kind(s), started_step(s) ? "a pause" : "a yield"));
        for (int k = 0; k < cells; ++k) {
            unsigned j = 0;
            while (j < *count && saved[j] != v->ref.slot + k) ++j;
            if (j < *count) continue;
            if (*count == FRAME_FIELDS) unsupported(v->name, format("more live locals in %s than its frame holds", step_kind(s)));
            saved[*count] = v->ref.slot + k;
            fields[*count] = frame_field(s, v->name, v->ref.slot + k);
            ++*count;
        }
    }
    for (Loop *loop = c->loop; loop; loop = loop->outer) {
        if (loop->driven) continue;
        if (loop->node->kind == EACH &&
            (!loop->carried[0] || (loop->source >= 0 && (!loop->source || loop->source > s->instance->arguments))))
            unsupported(loop->node->token, "a loop over something other than a range or a generator parameter, around a yield");
        for (int j = 0; j < 3; ++j) {
            int slot = j < 2 ? loop->carried[j] : loop->remaining;
            if (!slot) continue;
            unsigned k = 0;
            while (k < *count && saved[k] != slot) ++k;
            if (k < *count) continue;
            if (*count == FRAME_FIELDS) unsupported(site, format("more live locals in %s than its frame holds", step_kind(s)));
            saved[*count] = slot;
            fields[*count] = frame_field(s, site, slot);
            ++*count;
        }
    }
    for (YieldLoop *y = c->driving; y; y = y->driven_outer)
        if (y->generator) save_live(s, y->generator, site, saved, fields, count, remade, depth + 1);
}

static void resumable_pause(Check *s, Token *site) {
    Resumable *r = s->resumable;
    if (r->count == MAX_RESUMES) unsupported(site, format("more pauses in %s than its frame holds", step_kind(s)));
    int saved[FRAME_FIELDS], fields[FRAME_FIELDS];
    unsigned count = 0;
    Remade remade = {.count = 0};
    for (Check *c = s; c; c = c->paused_caller) {
        save_live(s, c, site, saved, fields, &count, &remade, 0);
    }
    for (unsigned j = 0; j < count; ++j) emit(s, site, POINTER_STORE, 0, r->frame->ref.slot, saved[j], (uint64_t)fields[j]);
    frame_store(s, site, FRAME_STATE, constant(s, site, I64, r->count + 1));
    emit(s, site, FINISH, 0, 0, 0, VOID);
    Label *resume = r->resume[r->count++] = label();
    bind_label(s, resume);
    for (unsigned j = 0; j < count; ++j) emit(s, site, POINTER_LOAD, saved[j], r->frame->ref.slot, 0, (uint64_t)fields[j]);
    for (unsigned j = 0; j < remade.count; ++j)
        emit(s, site, TEXT, remade.slots[j], 0, 0, remade.texts[j]->imm)->text = remade.texts[j]->text;
}

static void store_cells(Check *s, Token *site, Ref frame, Record *record_of, int at, Ref v, Type type) {
    int cells = saved_cells(type);
    Record *r = cells > 1 ? record(type) : NULL;
    for (int k = 0; k < cells; ++k) {
        Ref field = field_ref(frame, record_of->fields[at + k]);
        emit(s, site, COPY, field.slot, v.slot + k, 0, r ? r->flat[k] : type);
    }
}

static Ref fill_frame(Check *s, Node *call, Function *f) {
    Token *site = call->kind == METHOD ? call->name : call->a->token;
    if (f->scheme || f->contracts || f->rest || f->keywords || f->heap || f->stack || f->recursion)
        unsupported(f->name, "a generic, constrained or limited stored generator");
    if (param_cell(f, f->count) > FRAME_FIELDS) unsupported(f->name, "this many generator parameters");
    paused_body(f->body, 0);
    f->driven = true;
    generator_step(f);
    Record *frame = frame_record(f), *whole = value_record(f);
    Ref result = reference(slots(s, site, value_slots(whole->type)), whole->type);
    for (int j = 0; j < frame->count; ++j) {
        Ref field = field_ref(result, frame->fields[j]);
        emit(s, site, CONSTANT, field.slot, 0, 0, 0);
    }
    int count = 0;
    if (call->kind == METHOD) {
        Ref self = value(s, call->a, UNKNOWN);
        Record *r = record(self.type);
        if (r && r->view_of) r = r->view_of;
        if (linear(self.type) || r != f->receiver || !frame_param(f, 0))
            unsupported(call->name, "this receiver for a stored generator method");
        if (self.type != r->type) self = convert(s, call->name, self, r->type, false);
        store_cells(s, call->name, result, frame, param_cell(f, 0), self, r->type);
        count = 1;
    }
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->name || arg->a->kind == SPREAD) unsupported(arg->token, "named or spread arguments to a generator function");
        if (count == f->count) error(arg->token, "'%s' takes %d argument%s", f->name->text, f->count, f->count == 1 ? "" : "s");
        Param *param = &f->params[count];
        if (!param->type || param->reference || param->value || param->shape || (!frame_param(f, count) && !held_param(f, count)))
            unsupported(param->name, "a stored generator parameter other than a declared number, bool, record, string or list");
        Ref v = convert(s, arg->token, value(s, arg->a, param->type), param->type, false);
        if (frame_param(f, count)) store_cells(s, arg->token, result, frame, param_cell(f, count), v, param->type);
        else {
            Ref copy = snapshot(s, arg->token, v, true), field = field_ref(result, *held_field(f, count));
            for (int k = 0; k < value_slots(param->type); ++k)
                emit(s, arg->token, COPY, field.slot + k, copy.slot + k, 0, k ? I64 : param->type);
        }
        ++count;
    }
    if (count != f->count) error(call->token, "'%s' takes %d argument%s", f->name->text, f->count, f->count == 1 ? "" : "s");
    return result;
}

bool bind_paused_generator(Check *s, Node *assignment, Token *name) {
    Node *call = assignment->b;
    if (call->kind != CALL && call->kind != METHOD) return false;
    Function *f = yielding_function(s, call);
    if (!f) return false;
    if (assignment->type) unsupported(name, "a declared type on a stored generator");
    Ref binding = fill_frame(s, call, f);
    binding.known = false;
    Variable *var = declare(s, name, binding, false);
    var->stepper = generator_step(f);
    return true;
}

static Ref pull_paused(Check *s, Token *site, Variable *variable) {
    Function *f = generator_of(variable->ref.type), *step = generator_step(f);
    Node target = {.kind = IDENT, .token = variable->name};
    Node address = {.kind = ADDRESS_OF, .token = site, .a = &target, .name = variable->name};
    Ref args[MAX_ARGS];
    Record *frame = frame_record(f);
    if (value_record(f) == frame) {
        bool fixed = variable->immutable;
        variable->immutable = false;
        args[0] = value(s, &address, UNKNOWN);
        variable->immutable = fixed;
    } else {
        args[0] = reference(slots(s, site, 1), borrow_pointer_type(frame->type, 0, false, false));
        include_pointer(&args[0].pointer, (Pointer){.root = variable});
        emit(s, site, POINTER_ADDRESS, args[0].slot, variable->ref.slot, 0, frame->type);
        remember_pointer(s, site, args[0].slot, args[0].pointer);
        variable->used = variable->changed = true;
        int at = 1;
        for (int i = 0; i < f->count; ++i)
            if (held_param(f, i)) {
                args[at] = field_ref(variable->ref, *held_field(f, i));
                if (pointer_type(args[at].type)) args[at] = pointer_value(s, args[at]);
                ++at;
            }
    }
    Node callee = {.kind = IDENT, .token = step->name};
    Node call = {.kind = CALL, .token = site, .a = &callee};
    invoke_values(s, &call, step, (Ref){0}, args);
    Ref state = field_ref(variable->ref, frame_record(f)->fields[FRAME_STATE]);
    for (unsigned j = 0; j < 8 && f->abort_bindings[j]; ++j) {
        Binding *b = active_abort(s, site, f->abort_operations[j]);
        if (!b) continue;
        Label *running = label();
        Ref aborted = constant(s, site, I64, FRAME_ABORTED - j);
        emit(s, site, IF_COMPARE, 0, state.slot, aborted.slot, I64 | (NE << 8))->target = running;
        for (Variable *v = s->vars; v && v != b->abort_vars; v = v->next)
            if (linear(v->ref.type)) emit(s, site, END_BINDING, v->ref.slot, 0, 0, 0);
        leave_guards(s, site, b->abort_guards);
        jump(s, site, JUMP, 0, b->abort);
        bind_label(s, running);
    }
    return state;
}

Variable *paused_variable(Check *s, Node *n) {
    if (n->kind != IDENT) return NULL;
    Variable *variable = lookup(s, n->token, false);
    return variable && generator_of(variable->ref.type) ? variable : NULL;
}

static Ref paused_item(Token *site, Variable *variable) {
    Function *f = generator_of(variable->ref.type);
    if (!f->yield_typed) error(site, "a stored generator that never yields has no element type");
    Ref cell = field_ref(variable->ref, frame_record(f)->fields[f->item_cells ? f->item_at : FRAME_ITEM]);
    cell.type = f->yield_type;
    return cell;
}

Ref next_paused_generator(Check *s, Node *n, Variable *variable) {
    Token *site = n->name;
    if (!is(site, "next") || n->b || is(n->token, "->"))
        error(site, "a stored generator only supports .next() without arguments");
    if (s->contract || s->comptime_budget) unsupported(site, "pulling a stored generator in a contract or comptime");
    if (s->lifting) unsupported(site, "hoisting a stored generator pull");
    Label *empty = label(), *done = label();
    Ref state = pull_paused(s, site, variable);
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, state.slot, zero.slot, I64 | (LT << 8))->target = empty;
    Ref item = paused_item(site, variable);
    int width = value_slots(item.type);
    Ref result = reference(slots(s, site, width), item.type);
    Record *r = width > 1 ? record(item.type) : NULL;
    for (int k = 0; k < width; ++k) emit(s, site, COPY, result.slot + k, item.slot + k, 0, r ? r->flat[k] : item.type);
    jump(s, site, JUMP, 0, done);
    bind_label(s, empty);
    fallible(s, emit(s, site, FAIL, 0, 0, 0, NONE), NONE);
    bind_label(s, done);
    return result;
}

Ref generator_value(Check *s, Node *call, Function *f) {
    return fill_frame(s, call, f);
}

static void paused_loop(Check *s, Node *n, Variable *variable);

void drive_paused(Check *s, Variable *variable, YieldLoop *y) {
    Token *site = y->loop->token;
    Function *f = generator_of(variable->ref.type);
    y->caller = s;
    y->function = f;
    y->end = y->exit = label();
    y->outer = s->yielding;
    Label *start = label();
    bind_label(s, start);
    Ref state = pull_paused(s, site, variable);
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, state.slot, zero.slot, I64 | (LT << 8))->target = y->end;
    Ref item = paused_item(site, variable);
    if (y->typed) item = convert(s, site, item, y->item, false);
    else {
        y->item = item.type;
        y->typed = true;
    }
    Loop loop = {.step = label(), .end = y->exit, .node = y->loop, .outer = s->loop,
                 .scope = s->vars, .entry_clock = s->write_clock, .driven = true};
    s->loop = &loop;
    y->each(s, y, item);
    leave(s, loop.scope);
    bind_label(s, loop.step);
    s->loop = loop.outer;
    jump(s, site, JUMP, 0, start);
    bind_label(s, y->end);
}

bool iterate_paused_generator(Check *s, Node *n) {
    Variable *variable = paused_variable(s, n->b);
    if (!variable) return false;
    paused_loop(s, n, variable);
    return true;
}

void iterate_generator_value(Check *s, Node *n, Ref made) {
    Token *hidden = named_token(n->token, "looped generator");
    paused_loop(s, n, declare(s, hidden, local_slot(s, hidden, made), false));
}

static void paused_loop(Check *s, Node *n, Variable *variable) {
    Token *site = n->token;
    if (n->a) unsupported(site, "several loop variables over a stored generator");
    if (n->alignment || n->unroll || n->peel || n->interleave || n->bound || n->invariants ||
        (s->switching && s->switching->b == n))
        unsupported(site, "loop directives or bounds on a loop over a stored generator");
    Loop loop = {.step = label(), .end = label(), .node = n, .outer = s->loop,
                 .scope = s->vars, .entry_clock = s->write_clock, .driven = true};
    Label *start = label();
    s->loop = &loop;
    loop_header(s, &loop, start);
    Ref state = pull_paused(s, site, variable);
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, state.slot, zero.slot, I64 | (LT << 8))->target = loop.end;
    Ref item = paused_item(site, variable);
    if (!is(n->name, "_")) declare(s, n->name, local_slot(s, n->name, item), false)->parameter = true;
    statement(s, n->d);
    leave(s, loop.scope);
    bind_label(s, loop.step);
    jump(s, site, JUMP, 0, start);
    if (loop.motion) unsupported(site, "hoisting out of a loop over a stored generator");
    bind_label(s, loop.end);
    finish_text_view_loop(&loop);
    s->loop = loop.outer;
}

static void mark_pauses(Program *p);
static void kept_operands(Program *p, Function *at, Node *n, unsigned depth);

static bool handler_scalar_list(const Field *field) {
    Type type = unqualified(field->type), leaf = list_leaf(type);
    return list_depth(type) == 1 && (integer(leaf) || leaf == BOOL) && field->initial && field->initial->kind == ARRAY &&
           !field->shape;
}

enum { QUEUE_CAPACITY = 64, QUEUE_COUNT = 0, QUEUE_HEAD = 1, QUEUE_ITEMS = 2 };

static size_t continuation_stride(Program *p) {
    return QUEUE_ITEMS + (size_t)QUEUE_CAPACITY * (size_t)p->continuation->count;
}

bool builtin_start(Module *m, Token *name) {
    if (!is(name, "start") || resolve(m, name)) return false;
    for (Import *i = m->imports; i; i = i->next)
        if (!i->qualified && i->alias && is(name, i->alias->text)) return false;
    return true;
}

static Node *new_node(int kind, Token *token) {
    Node *n = allocate(sizeof(Node));
    n->kind = kind;
    n->token = token;
    return n;
}

static bool library_operation(Program *p, const char *name) {
    for (Module *m = p->modules; m; m = m->next)
        for (Record *r = m->records; r; r = r->next)
            for (HandlerArm *arm = r->arms; arm; arm = arm->next)
                if (is(arm->function->start, name)) return true;
    return false;
}

Function *named_task(Module *m, Node *target) {
    if (target->kind == IDENT) {
        Function *f = resolve(m, target->token);
        for (Import *i = m->imports; !f && i; i = i->next)
            if (!i->qualified && i->module && is(target->token, i->alias->text)) {
                f = resolve_public(i->module, target->token);
                if (f) i->used = true;
            }
        return f;
    }
    if (target->kind == FIELD && target->a->kind == IDENT)
        for (Import *i = m->imports; i; i = i->next)
            if (i->qualified && i->module && is(target->a->token, i->alias->text)) {
                Function *f = resolve_public(i->module, target->name);
                if (f) i->used = true;
                return f;
            }
    return NULL;
}

static bool task_target(Node *call) {
    if (call->kind == CALL) return call->a->kind == IDENT;
    return call->kind == METHOD && call->a->kind == IDENT;
}

static void library_tasks(Program *p, Node *n, bool spawn, bool await, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == SPAWN && spawn) {
            Node *call = n->a;
            if (!task_target(call))
                unsupported(n->token, "spawning anything but a named function call with a library scheduler");
            Node *target = new_node(ARGUMENT, call->a->token);
            if (call->kind == CALL) target->a = new_node(IDENT, call->a->token);
            else {
                target->a = new_node(FIELD, call->token);
                target->a->a = call->a;
                target->a->name = call->name;
            }
            target->next = call->b;
            Node *started = new_node(CALL, n->token);
            started->a = new_node(IDENT, named_token(n->token, "start"));
            started->b = target;
            Node *argument = new_node(ARGUMENT, n->token);
            argument->a = started;
            n->kind = PERFORM;
            n->name = named_token(n->token, "Spawn");
            n->a = NULL;
            n->b = argument;
        } else if (n->kind == AWAIT && await) {
            Node *argument = new_node(ARGUMENT, n->token);
            argument->a = n->a;
            n->kind = PERFORM;
            n->name = named_token(n->token, "Join");
            n->a = NULL;
            n->b = argument;
        }
        library_tasks(p, n->a, spawn, await, depth + 1);
        library_tasks(p, n->b, spawn, await, depth + 1);
        library_tasks(p, n->c, spawn, await, depth + 1);
        library_tasks(p, n->d, spawn, await, depth + 1);
    }
}

static void collect_started(Program *p, Module *m, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == CALL && n->a && n->a->kind == IDENT && builtin_start(m, n->a->token) &&
            n->b && n->b->a && (n->b->a->kind == IDENT || n->b->a->kind == FIELD)) {
            Function *f = named_task(m, n->b->a);
            if (f && !f->started && !f->receiver && !f->member && !f->test) {
                if (p->started_count == 64) unsupported(n->token, "more than 64 functions started as continuations");
                p->started[p->started_count++] = f;
                f->started = p->started_count;
            }
        }
        collect_started(p, m, n->a, depth + 1);
        collect_started(p, m, n->b, depth + 1);
        collect_started(p, m, n->c, depth + 1);
        collect_started(p, m, n->d, depth + 1);
    }
}

static bool starts_parameter(Module *m, Node *n, Token *name, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == CALL && n->a && n->a->kind == IDENT && builtin_start(m, n->a->token) && n->b && n->b->a &&
            n->b->a->kind == IDENT && is(n->b->a->token, name->text))
            return true;
        if (starts_parameter(m, n->a, name, depth + 1) || starts_parameter(m, n->b, name, depth + 1) ||
            starts_parameter(m, n->c, name, depth + 1) || starts_parameter(m, n->d, name, depth + 1))
            return true;
    }
    return false;
}

static Function *called_function(Module *m, Node *n, Node **args) {
    *args = n->b;
    if (n->kind == CALL && n->a && n->a->kind == IDENT && builtin_start(m, n->a->token) && n->b && n->b->a &&
        (n->b->a->kind == IDENT || n->b->a->kind == FIELD)) {
        *args = n->b->next;
        return named_task(m, n->b->a);
    }
    if (n->kind == CALL && n->a && n->a->kind == IDENT) return named_task(m, n->a);
    if (n->kind != METHOD || !n->a || n->a->kind != IDENT || !n->name) return NULL;
    Node field = {.kind = FIELD, .token = n->token, .a = n->a, .name = n->name};
    return named_task(m, &field);
}

static bool passes_parameter(Program *p, Module *m, Node *n, Token *name, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        Node *args;
        Function *callee = called_function(m, n, &args);
        if (callee) {
            int k = 0;
            for (Node *arg = args; callee->task_params && arg; arg = arg->next, ++k)
                if (!arg->name && k < callee->count && (callee->task_params >> k & 1) && arg->a &&
                    arg->a->kind == IDENT && is(arg->a->token, name->text))
                    return true;
        }
        if (passes_parameter(p, m, n->a, name, depth + 1) || passes_parameter(p, m, n->b, name, depth + 1) ||
            passes_parameter(p, m, n->c, name, depth + 1) || passes_parameter(p, m, n->d, name, depth + 1))
            return true;
    }
    return false;
}

static bool assigns_name(Node *n, const char *name, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if ((n->kind == ASSIGN || n->kind == UPDATE) && n->a && n->a->kind == IDENT && is(n->a->token, name)) return true;
        if ((n->kind == EACH || n->kind == FOR) && n->a && n->a->kind == IDENT && is(n->a->token, name)) return true;
        if (assigns_name(n->a, name, depth + 1) || assigns_name(n->b, name, depth + 1) ||
            assigns_name(n->c, name, depth + 1) || assigns_name(n->d, name, depth + 1))
            return true;
    }
    return false;
}

static unsigned capture_candidates(Function *lambda) {
    Function *owner = lambda->owner;
    unsigned count = 0;
    for (Token *t = lambda->start; t < lambda->end; ++t) {
        if (t->kind != NAME || (t > lambda->start && is(t - 1, "."))) continue;
        bool own = false;
        for (int j = 0; j < lambda->count && !own; ++j) own = is(t, lambda->params[j].name->text);
        if (own || !owner) continue;
        bool seen = false;
        for (Token *u = lambda->start; u < t && !seen; ++u) seen = u->kind == NAME && is(u, t->text);
        if (seen) continue;
        bool outer = false;
        for (int j = 0; j < owner->count && !outer; ++j) outer = is(t, owner->params[j].name->text);
        if (outer || assigns_name(owner->body, t->text, 0)) ++count;
    }
    return count;
}

static void start_lambda(Program *p, Function *f, Token *site) {
    if (f->started || f->moves_captures) return;
    if (p->started_count == 64) unsupported(site, "more than 64 functions started as continuations");
    p->started[p->started_count++] = f;
    f->started = p->started_count;
    f->capture_reserve = capture_candidates(f);
}

static void start_passed(Program *p, Module *m, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        Node *args;
        Function *callee = called_function(m, n, &args);
        if (callee) {
            int k = 0;
            for (Node *arg = args; callee->task_params && arg; arg = arg->next, ++k) {
                if (arg->name || k >= callee->count || !(callee->task_params >> k & 1) || !arg->a ||
                    (arg->a->kind != IDENT && arg->a->kind != FIELD && arg->a->kind != LAMBDA))
                    continue;
                if (arg->a->kind == LAMBDA) {
                    start_lambda(p, lambda_function(m, arg->a->token), arg->token);
                    continue;
                }
                Function *f = named_task(m, arg->a);
                if (f && !f->started && !f->receiver && !f->member && !f->test) {
                    if (p->started_count == 64) unsupported(arg->token, "more than 64 functions started as continuations");
                    p->started[p->started_count++] = f;
                    f->started = p->started_count;
                }
            }
        }
        start_passed(p, m, n->a, depth + 1);
        start_passed(p, m, n->b, depth + 1);
        start_passed(p, m, n->c, depth + 1);
        start_passed(p, m, n->d, depth + 1);
    }
}

static void start_assigned(Program *p, Module *m, Node *body, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == ASSIGN && n->a && n->a->kind == IDENT && n->b && n->b->kind == LAMBDA &&
            starts_parameter(m, body, n->a->token, 0)) {
            start_lambda(p, lambda_function(m, n->b->token), n->token);
        }
        if (n->kind == ASSIGN && n->a && n->a->kind == IDENT && n->b && (n->b->kind == IDENT || n->b->kind == FIELD) &&
            starts_parameter(m, body, n->a->token, 0)) {
            Function *f = named_task(m, n->b);
            if (f && !f->started && !f->receiver && !f->member && !f->test) {
                if (p->started_count == 64) unsupported(n->token, "more than 64 functions started as continuations");
                p->started[p->started_count++] = f;
                f->started = p->started_count;
            }
        }
        start_assigned(p, m, body, n->a, depth + 1);
        start_assigned(p, m, body, n->b, depth + 1);
        start_assigned(p, m, body, n->c, depth + 1);
        start_assigned(p, m, body, n->d, depth + 1);
    }
}

static void collect_passed(Program *p) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (Module *m = p->modules; m; m = m->next)
            for (Function *f = m->functions; f; f = f->next)
                for (int k = 0; k < f->count && k < 64; ++k) {
                    if (f->task_params >> k & 1) continue;
                    if (starts_parameter(m, f->body, f->params[k].name, 0) ||
                        passes_parameter(p, m, f->body, f->params[k].name, 0)) {
                        f->task_params |= (uint64_t)1 << k;
                        changed = true;
                    }
                }
    }
    for (Module *m = p->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            start_passed(p, m, f->body, 0);
            start_assigned(p, m, f->body, f->body, 0);
        }
        for (Function *f = m->lambdas; f; f = f->next) {
            start_passed(p, m, f->body, 0);
            start_assigned(p, m, f->body, f->body, 0);
        }
    }
}

void prepare_continuations(Program *p) {
    Token *site = NULL;
    bool fields = false;
    bool spawn = library_operation(p, "Spawn"), await = library_operation(p, "Join");
    if (spawn || await)
        for (Module *m = p->modules; m; m = m->next)
            for (Function *f = m->functions; f; f = f->next) library_tasks(p, f->body, spawn, await, 0);
    if (spawn || await)
        for (Module *m = p->modules; m; m = m->next)
            for (Function *f = m->lambdas; f; f = f->next) library_tasks(p, f->body, spawn, await, 0);
    for (Module *m = p->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) collect_started(p, m, f->body, 0);
        for (Function *f = m->lambdas; f; f = f->next) collect_started(p, m, f->body, 0);
    }
    collect_passed(p);
    for (Module *m = p->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            for (HandlerArm *arm = r->arms; arm; arm = arm->next) {
                Function *f = arm->function;
                if (!f->keeps) continue;
                if (p->keeping_count == 64) unsupported(f->continuation, "more than 64 handler arms that keep their continuation");
                p->keeping[p->keeping_count++] = f;
                f->keeping = p->keeping_count;
                if (!f->result) {
                    f->result = VOID;
                    f->outcomes |= PANIC | ERROR;
                }
                unsigned cells = (unsigned)arm_cell(f, f->count);
                if (cells > p->continuation_args) p->continuation_args = cells;
                site = f->continuation;
            }
            for (int j = 0; r->arms && j < r->count; ++j)
                fields |= (!r->fields[j].type || handler_scalar_list(&r->fields[j])) && r->fields[j].initial;
        }
    }
    if (!p->started_count && !p->keeping_count && !fields) return;
    mark_pauses(p);
    for (Module *m = p->modules; m; m = m->next)
        for (Function *f = m->functions; f; f = f->next)
            if (f->started || f->pauses) kept_operands(p, f, f->body, 0);
    if (!site) site = p->started_count ? p->started[0]->name : p->modules->functions->name;
    unsigned body = FRAME_PARAMS + 2;
    for (unsigned j = 0; j < p->started_count; ++j) {
        Function *f = p->started[j];
        f->yields = false;
        if (f->scheme || f->rest || f->keywords || f->heap || f->stack || f->yields)
            unsupported(f->name, "starting a generic, limited or generating function as a continuation");
        unsigned untyped = 0;
        for (int i = 0; i < f->count; ++i) {
            Param *param = &f->params[i];
            if (!param->type && !param->reference && !param->atomic && !param->value && !param->shape && !param->rest) {
                f->inferred_params = true;
                ++untyped;
            } else if (!param->type || !frame_param(f, i))
                unsupported(param->name, "a started function's parameter other than a number, bool or record of them");
        }
        if (f->capture_reserve) f->inferred_params = true;
        unsigned need = (unsigned)param_cell(f, f->count) + untyped + 6 * f->capture_reserve + frame_need(f, f->body, 0) +
                        f->kept_cells + 2;
        if (need > body) body = need;
    }
    if (p->keeping_count && p->continuation_args < RESUME_CELLS) p->continuation_args = RESUME_CELLS;
    unsigned cells = body + p->continuation_args + 3;
    if (p->continuation_args + 3 + FRAME_PARAMS + 2 > FRAME_FIELDS)
        unsupported(site, "operation arguments that need more than 57 words when their arm keeps the continuation");
    if (cells > FRAME_FIELDS) cells = FRAME_FIELDS;
    Record *cont = p->continuation = new_record(NULL, named_token(site, "continuation"));
    cont->fields = allocate(cells * sizeof(Field));
    for (unsigned j = 0; j < cells; ++j)
        cont->fields[j] = (Field){.name = named_token(site, format("cell%u", j)), .type = I64};
    cont->count = (int)cells;
    cont->defined = true;
    value_slots(cont->type);
    for (unsigned j = 0; j < p->started_count; ++j) {
        Function *f = p->started[j];
        f->frame = cont;
        paused_body(f->body, 0);
        f->driven = true;
    }
    for (unsigned j = 0; j < p->keeping_count; ++j) {
        Function *f = p->keeping[j];
        Param *params = allocate((size_t)(f->count + 1) * sizeof(Param));
        if (f->count) memcpy(params, f->params, (size_t)f->count * sizeof(Param));
        params[f->count] = (Param){.name = f->continuation, .type = cont->type};
        f->params = params;
        ++f->count;
    }
    size_t stride = continuation_stride(p);
    for (Module *m = p->modules; m; m = m->next)
        for (Record *r = m->records; r; r = r->next) {
            if (!r->arms) continue;
            for (int j = 0; j < r->count; ++j) {
                Field *field = &r->fields[j];
                bool scalars = handler_scalar_list(field);
                if ((field->type && !scalars) || !field->initial) continue;
                bool queue = field->initial->kind == ARRAY;
                if (!r->state_lists) r->state_lists = allocate((size_t)r->count * sizeof(Type));
                if (queue) r->state_lists[j] = scalars ? list_leaf(unqualified(field->type)) : cont->type;
                if (queue && !p->continuation_queue) {
                    p->continuation_queue = new_record(NULL, named_token(site, "continuation list"));
                    p->continuation_queue->defined = true;
                }
                field->type = queue ? p->continuation_queue->type : cont->type;
                if (!r->continuation_cells) r->continuation_cells = allocate((size_t)r->count * stride * sizeof(AtomicCell *));
                size_t used = scalars ? QUEUE_ITEMS + QUEUE_CAPACITY : queue ? stride : cells;
                for (size_t c = used; c-- > 0;) {
                    AtomicCell *cell = allocate(sizeof(AtomicCell));
                    *cell = (AtomicCell){.name = named_token(field->name, format("%s.%s.%zu", r->name->text, field->name->text, c)),
                                         .type = I64, .used = true, .retained = true, .next = m->atomics};
                    m->atomics = cell;
                    r->continuation_cells[(size_t)j * stride + c] = cell;
                }
            }
        }
}

static bool performs_kept(Program *p, Function *at, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == PERFORM)
            for (unsigned j = 0; j < p->keeping_count; ++j)
                if (is(n->name, p->keeping[j]->start->text)) return true;
        if ((n->kind == CALL || n->kind == METHOD) && n != at->body) {
            Function *f = called_generator(at->module, at, n);
            if (f && f->pauses && f != at) return true;
        }
        if (performs_kept(p, at, n->a, depth + 1) || performs_kept(p, at, n->b, depth + 1) ||
            performs_kept(p, at, n->c, depth + 1) || performs_kept(p, at, n->d, depth + 1))
            return true;
    }
    return false;
}

static bool pause_node(Program *p, Function *at, Node *n) {
    if (n->kind == PERFORM) {
        for (unsigned j = 0; j < p->keeping_count; ++j)
            if (is(n->name, p->keeping[j]->start->text)) return true;
        return false;
    }
    if (n->kind != CALL) return false;
    Function *f = called_generator(at->module, at, n);
    return f && f->pauses;
}

static bool pausing_method_name(Program *p, Token *name) {
    for (Module *m = p->modules; m; m = m->next)
        for (Function *f = m->functions; f; f = f->next)
            if (f->pauses && f->receiver && is(f->name, name->text)) return true;
    return false;
}

static bool subtree_pauses(Program *p, Function *at, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (pause_node(p, at, n) || (n->kind == METHOD && pausing_method_name(p, n->name))) return true;
        if (subtree_pauses(p, at, n->a, depth + 1) || subtree_pauses(p, at, n->b, depth + 1) ||
            subtree_pauses(p, at, n->c, depth + 1) || subtree_pauses(p, at, n->d, depth + 1))
            return true;
    }
    return false;
}

static void kept_operands(Program *p, Function *at, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        Node *ordered[MAX_ARGS + 2];
        unsigned count = 0;
        if (n->kind == BINARY || n->kind == INDEX) {
            ordered[count++] = n->a;
            if (n->kind == INDEX || (!is(n->token, "&&") && !is(n->token, "||"))) ordered[count++] = n->b;
        } else if (n->kind == CHAIN) {
            ordered[count++] = n->a;
            for (Node *part = n->b; part && count < MAX_ARGS + 2; part = part->next) ordered[count++] = part->a;
        } else if (n->kind == CALL || n->kind == METHOD) {
            if (n->kind == METHOD) ordered[count++] = n->a;
            for (Node *arg = n->b; arg && count < MAX_ARGS + 2; arg = arg->next) ordered[count++] = arg->a;
        } else if (n->kind == ASSIGN && n->a && n->a->kind == INDEX) {
            ordered[count++] = n->a->b;
            ordered[count++] = n->b;
        }
        for (unsigned j = 1; j < count; ++j) {
            if (!ordered[j] || !subtree_pauses(p, at, ordered[j], 0)) continue;
            for (unsigned i = 0; i < j; ++i) {
                Node *before = ordered[i];
                if (!before || before->kind == IDENT || before->kind == LITERAL || pause_node(p, at, before)) continue;
                unsigned k = 0;
                while (k < p->kept_count && p->kept_nodes[k] != before) ++k;
                if (k < p->kept_count) continue;
                at->kept_cells += PAUSED_RESULT_CELLS;
                if (!(p->kept_count & 15)) {
                    Node **grown = allocate((p->kept_count + 16) * sizeof(Node *));
                    if (p->kept_count) memcpy(grown, p->kept_nodes, p->kept_count * sizeof(Node *));
                    p->kept_nodes = grown;
                }
                p->kept_nodes[p->kept_count++] = before;
            }
        }
        kept_operands(p, at, n->a, depth + 1);
        kept_operands(p, at, n->b, depth + 1);
        kept_operands(p, at, n->c, depth + 1);
        kept_operands(p, at, n->d, depth + 1);
    }
}

static bool body_performs(Module *m, Function *at, Node *n, unsigned depth) {
    for (; n && depth < MAX_DEPTH; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == PERFORM) return true;
        if (n->kind == CALL || n->kind == METHOD) {
            Function *f = called_generator(m, at, n);
            if (f && f->performs) return true;
        }
        if (body_performs(m, at, n->a, depth + 1) || body_performs(m, at, n->b, depth + 1) ||
            body_performs(m, at, n->c, depth + 1) || body_performs(m, at, n->d, depth + 1))
            return true;
    }
    return false;
}

void mark_performs(Program *p) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (Module *m = p->modules; m; m = m->next)
            for (Function *f = m->functions; f; f = f->next) {
                if (f->performs || f->test || f->implicit || !f->body) continue;
                if (body_performs(m, f, f->body, 0)) f->performs = changed = true;
            }
    }
}

static void mark_pauses(Program *p) {
    bool changed = p->keeping_count > 0;
    while (changed) {
        changed = false;
        for (Module *m = p->modules; m; m = m->next)
            for (Function *f = m->functions; f; f = f->next) {
                if (f->pauses || f->started || f->handler_owner || f->test || f->implicit || !f->body) continue;
                if (performs_kept(p, f, f->body, 0)) f->pauses = changed = true;
            }
    }
}

static int continuation_slot(Program *p, unsigned which) {
    unsigned cells = (unsigned)p->continuation->count;
    return (int)(which < 3 ? cells - 1 - which : cells - 3 - p->continuation_args + (which - 3));
}


int continuation_field(Check *s, Token *name) {
    Record *r = binding_function(s)->handler_owner;
    if (!r || !r->continuation_cells) return -1;
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].type == s->program->continuation->type && is(name, r->fields[j].name->text)) return j;
    return -1;
}

Ref continuation_none(Check *s, Token *site) {
    Record *cont = s->program->continuation;
    Ref v = reference(slots(s, site, value_slots(cont->type)), cont->type);
    for (int j = 0; j < cont->count; ++j) emit(s, site, CONSTANT, v.slot + j, 0, 0, 0);
    return v;
}

void continuation_reset(Check *s, Token *site, Record *r, int field) {
    Record *cont = s->program->continuation;
    Ref zero = constant(s, site, I64, 0);
    for (int c = 0; c < cont->count; ++c) {
        Instruction *ins = emit(s, site, ATOMIC_OP, 0, zero.slot, 0, I64 | (ATOM_STORE << 8) | (RELAXED << 16));
        ins->cell = r->continuation_cells[(size_t)field * continuation_stride(s->program) + (size_t)c];
    }
}

Ref continuation_load(Check *s, Token *site, int field, bool take) {
    Record *r = binding_function(s)->handler_owner, *cont = s->program->continuation;
    Ref v = reference(slots(s, site, value_slots(cont->type)), cont->type);
    for (int c = 0; c < cont->count; ++c) {
        Instruction *ins = emit(s, site, ATOMIC_OP, v.slot + c, 0, 0, I64 | (ATOM_LOAD << 8) | (RELAXED << 16));
        ins->cell = r->continuation_cells[(size_t)field * continuation_stride(s->program) + (size_t)c];
    }
    if (take) {
        Ref zero = constant(s, site, I64, 0);
        Instruction *ins = emit(s, site, ATOMIC_OP, 0, zero.slot, 0, I64 | (ATOM_STORE << 8) | (RELAXED << 16));
        ins->cell = r->continuation_cells[(size_t)field * continuation_stride(s->program) + (size_t)continuation_slot(s->program, CONT_STEP)];
    }
    return v;
}

Ref continuation_take(Check *s, Token *site, Variable *v) {
    Program *p = s->program;
    Record *cont = p->continuation;
    v->used = true;
    Ref copy = reference(slots(s, site, value_slots(cont->type)), cont->type);
    for (int j = 0; j < cont->count; ++j) emit(s, site, COPY, copy.slot + j, v->ref.slot + j, 0, I64);
    emit(s, site, CONSTANT, v->ref.slot + continuation_slot(p, CONT_STEP), 0, 0, 0);
    return copy;
}

static Ref continuation_value(Check *s, Node *n) {
    Record *cont = s->program->continuation;
    if (n->kind == LITERAL && is(n->token, "none")) return continuation_none(s, n->token);
    Ref v = value(s, n, cont->type);
    if (v.type != cont->type) error(n->token, "expected a paused continuation or none");
    return v;
}

void continuation_store(Check *s, Node *n, int field) {
    Record *r = binding_function(s)->handler_owner, *cont = s->program->continuation;
    if (n->kind != ASSIGN || n->type || n->mode || n->name)
        unsupported(n->token, "changing a continuation field other than by assigning it");
    Ref v = continuation_value(s, n->b);
    for (int c = 0; c < cont->count; ++c) {
        Instruction *ins = emit(s, n->token, ATOMIC_OP, 0, v.slot + c, 0, I64 | (ATOM_STORE << 8) | (RELAXED << 16));
        ins->cell = r->continuation_cells[(size_t)field * continuation_stride(s->program) + (size_t)c];
    }
}

bool continuation_type(Program *p, Type type) {
    return p->continuation && type == p->continuation->type;
}

Ref continuation_empty(Check *s, Token *site, Ref c, bool empty) {
    Program *p = s->program;
    Ref step = field_ref(c, p->continuation->fields[continuation_slot(p, CONT_STEP)]);
    Ref zero = constant(s, site, I64, 0);
    int dst = slots(s, site, 1);
    emit(s, site, COMPARE, dst, step.slot, zero.slot, I64 | ((empty ? EQ : NE) << 8));
    return reference(dst, BOOL);
}

static void refuse_inferred_start(Token *site) {
    unsupported(site, "starting a function without declared parameter types under these handlers; declare the types of its parameters");
}

void refuse_unreached_starts(Program *p) {
    for (unsigned j = 0; j < p->pending_count; ++j)
        if (p->pending_within[j]->low_started) refuse_inferred_start(p->pending_sites[j]);
}

Ref continuation_start(Check *s, Node *n) {
    Program *p = s->program;
    Token *site = n->a->token;
    if (!n->b || n->b->name || (n->b->a->kind != IDENT && n->b->a->kind != FIELD)) error(site, "start expects the function to run");
    Variable *held = n->b->a->kind == IDENT ? lookup(s, n->b->a->token, false) : NULL;
    if (held) held->used = true;
    Function *f = held ? NULL : named_task(s->module, n->b->a);
    Record *held_type = held ? record(held->ref.type) : NULL;
    if (held_type && held_type->callable && held_type->count == held_type->callable->captures) f = held_type->callable;
    if (!f || !f->started) error(n->b->token, "start expects a named function or a lambda, or a parameter or local that holds one");
    Record *cont = p->continuation;
    Ref result = continuation_none(s, site);
    uint64_t code = f->started;
    Context *at = continuation_context(s, site);
    depend_on_handlers(s);
    if (at && step_fits(s, f, at)) {
        unsigned c = 0;
        while (c < p->start_context_count && p->start_contexts[c] != at) ++c;
        if (c == 64) unsupported(site, "starting functions under more than 64 different sets of handlers");
        if (c == p->start_context_count) p->start_contexts[p->start_context_count++] = at;
        code += STARTED_CONTEXT * (c + 1);
    }
    if (code < STARTED_CONTEXT) f->low_started = true;
    if (f->inferred_params && code < STARTED_CONTEXT) {
        if (!p->low_step || p->pending_count == 64) refuse_inferred_start(site);
        p->pending_within[p->pending_count] = p->low_step;
        p->pending_sites[p->pending_count++] = site;
    }
    emit(s, site, CONSTANT, result.slot + continuation_slot(p, CONT_STEP), 0, 0, code);
    int count = 0, explicit = f->count - f->captures;
    for (int j = 0; j < f->captures; ++j)
        if (f->params[explicit + j].reference)
            unsupported(site, format("starting a lambda that changes '%s', which it captures", f->params[explicit + j].name->text));
    Node *arg = n->b->next;
    for (; arg || (count >= explicit && count < f->count); arg = arg ? arg->next : NULL) {
        bool captured = count >= explicit;
        if (arg && captured) error(arg->token, "'%s' takes %d argument%s", f->name->text, explicit, explicit == 1 ? "" : "s");
        if (arg && (arg->name || arg->a->kind == SPREAD)) unsupported(arg->token, "named or spread arguments to start");
        if (count == f->count) error(arg->token, "'%s' takes %d argument%s", f->name->text, f->count, f->count == 1 ? "" : "s");
        Param *param = &f->params[count];
        Token *where = arg ? arg->token : site;
        Ref v;
        if (captured) {
            Ref given = field_ref(held->ref, held_type->fields[count - explicit]);
            Type type = unqualified(given.type) == BOOL || integer(given.type) || floating(given.type) ? unqualified(given.type) : given.type;
            if (!saved_cells(type)) unsupported(param->name, "starting a lambda that captures a value other than a number, bool or record of them");
            if (param->type && param->type != type) error(param->name, "a lambda started with captures of different types");
            if (!param->type && f->step) error(param->name, "the type of '%s' is needed before its first start; declare it", param->name->text);
            param->type = type;
            v = convert(s, where, given, type, false);
        } else if (!param->type) {
            if (f->step) error(param->name, "the type of '%s' is needed before its first start; declare it", param->name->text);
            Ref given = value(s, arg->a, UNKNOWN);
            Type type = unqualified(given.type) == BOOL || integer(given.type) || floating(given.type) ? unqualified(given.type) : given.type;
            if (!saved_cells(type))
                unsupported(arg->token, "starting a function with an argument other than a number, bool, record of them or function that captures only those");
            param->type = type;
            v = convert(s, arg->token, given, type, false);
        } else v = convert(s, where, value(s, arg->a, param->type), param->type, false);
        if (param_cell(f, count) + saved_cells(param->type) > cont->count)
            unsupported(where, "starting a function whose arguments do not fit in its continuation");
        store_cells(s, where, result, cont, param_cell(f, count), v, param->type);
        ++count;
    }
    if (count != f->count) error(n->token, "'%s' takes %d argument%s", f->name->text, f->count, f->count == 1 ? "" : "s");
    return result;
}

static Ref paused_value(Check *s, Token *site, Ref v) {
    Ref kept = reference(slots(s, site, value_slots(v.type)), v.type);
    copy_cells(s, site, kept.slot, v);
    Variable *var = declare(s, named_token(site, format("paused value %u", ++paused_values)), kept, true);
    var->used = true;
    var->paused_copy = true;
    return kept;
}

Ref continuation_pause(Check *s, Node *n, Function *arm, Type expected) {
    Program *p = s->program;
    Token *site = n->name;
    int count = 0;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name || arg->a->kind == SPREAD) unsupported(arg->token, "named or spread operation arguments");
        if (count + 1 >= arm->count) error(arg->token, "too many arguments for '%s'", n->name->text);
        Type declared = arm->params[count].type;
        Ref v = value(s, arg->a, declared ? declared : UNKNOWN);
        if (declared) v = convert(s, arg->token, v, declared, false);
        int cells = arm_cells(v.type);
        Record *r = cells && !integer(v.type) && unqualified(v.type) != BOOL ? record(v.type) : NULL;
        if (!cells || (r && !declared))
            unsupported(arg->token, "an operation argument other than an integer, a bool or a declared record of them when its arm keeps the continuation");
        int at = arm_cell(arm, count);
        for (int k = 0; k < cells; ++k) {
            Ref part = r ? reference(v.slot + k, r->flat[k]) : v;
            frame_store(s, arg->token, continuation_slot(p, CONT_ARG + (unsigned)(at + k)), cell_word(s, arg->token, part));
        }
        ++count;
    }
    if (count + 1 != arm->count) error(site, "'%s' takes %d argument%s here", n->name->text, arm->count - 1, arm->count == 2 ? "" : "s");
    frame_store(s, site, continuation_slot(p, CONT_OP), constant(s, site, I64, arm->keeping));
    resumable_pause(s, site);
    Ref word = frame_load(s, site, continuation_slot(p, CONT_VALUE), I64);
    Ref given;
    Record *wanted = unqualified(expected) != BOOL && !integer(expected) && arm_cells(expected) ? record(expected) : NULL;
    if (wanted) {
        int cells = arm_cells(expected);
        if ((unsigned)cells > p->continuation_args)
            unsupported(site, "a record resume value larger than 6 words or than the operation arguments of this program");
        Ref op = frame_load(s, site, continuation_slot(p, CONT_OP), I64);
        Label *bad = label(), *good = label();
        emit(s, site, IF_COMPARE, 0, op.slot, constant(s, site, I64, RECORD_RESUME).slot, I64 | (NE << 8))->target = bad;
        emit(s, site, IF_COMPARE, 0, word.slot, constant(s, site, I64, (int64_t)wanted->type).slot, I64 | (EQ << 8))->target = good;
        bind_label(s, bad);
        Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
        fail->reasons = 1u << P_INVARIANT;
        fallible(s, fail, PANIC);
        bind_label(s, good);
        frame_store(s, site, continuation_slot(p, CONT_OP), constant(s, site, I64, 0));
        given = reference(slots(s, site, cells), expected);
        for (int k = 0; k < cells; ++k) {
            Ref cell = frame_load(s, site, continuation_slot(p, CONT_ARG + (unsigned)k), I64);
            cell_value(s, site, cell, wanted->flat[k], given.slot + k);
        }
        return paused_value(s, site, given);
    }
    if (unqualified(expected) == BOOL) {
        given = reference(slots(s, site, 1), BOOL);
        emit(s, site, COMPARE, given.slot, word.slot, constant(s, site, I64, 0).slot, I64 | (NE << 8));
    } else given = stored_word(s, site, word, I32);
    return paused_value(s, site, given);
}

Ref hold_across_pause(Check *s, Node *n, Ref v) {
    Program *p = s->program;
    unsigned k = 0;
    while (k < p->kept_count && p->kept_nodes[k] != n) ++k;
    if (k == p->kept_count || !v.type || v.type == VOID) return v;
    if (!saved_cells(v.type))
        unsupported(n->token, "a value other than a number, a bool or a record of them computed before an operation "
                              "that may pause in the same expression");
    return paused_value(s, n->token, v);
}

static void continuation_step(Check *s, Token *site, Function *f, Token *hidden, Context *inner) {
    Function *stepper = generator_step(f);
    Node target = {.kind = IDENT, .token = hidden};
    Node address = {.kind = ADDRESS_OF, .token = site, .a = &target, .name = hidden};
    Ref args[1] = {value(s, &address, UNKNOWN)};
    Context *context = s->context;
    s->context = inner;
    Node callee = {.kind = IDENT, .token = stepper->name};
    Node call = {.kind = CALL, .token = site, .a = &callee};
    invoke_values(s, &call, stepper, (Ref){0}, args);
    s->context = context;
}

static bool resolved_task(Function *f) {
    if (f->owner && !f->captures_resolved) return false;
    for (int i = 0; i < f->count; ++i)
        if (!f->params[i].type) return false;
    return true;
}

static Function *continuation_dispatcher(Check *s, Token *site) {
    Program *p = s->program;
    if (p->dispatch) return p->dispatch->function;
    Function *f = allocate(sizeof(Function));
    f->name = named_token(site, "continuation dispatch");
    f->module = s->module;
    f->start = f->end = site;
    f->implicit = true;
    f->count = 2;
    f->params = allocate(2 * sizeof(Param));
    f->params[0] = (Param){.name = named_token(site, "continuation frame"), .type = POINTER_TYPE | p->continuation->type};
    f->params[1] = (Param){.name = named_token(site, "continuation step"), .type = I64};
    Node *call = new_node(CALL, site);
    call->a = new_node(IDENT, f->name);
    f->body = new_node(EVAL, site);
    f->body->a = call;
    Type args[2] = {f->params[0].type, I64};
    p->dispatch = deferred_instance(p, f, args);
    return f;
}

bool continuation_dispatch_call(Check *s, Node *n) {
    Program *p = s->program;
    if (!p->dispatch || s->instance != p->dispatch || n->a->kind != IDENT || n->a->token != p->dispatch->function->name) return false;
    Function *d = p->dispatch->function;
    Token *site = n->token;
    Node frame_name = {.kind = IDENT, .token = d->params[0].name};
    Node step_name = {.kind = IDENT, .token = d->params[1].name};
    Ref frame = value(s, &frame_name, UNKNOWN), step = value(s, &step_name, I64);
    Label *done = label();
    bool emitted[64][64] = {{false}};
    bool progress = true;
    while (progress) {
        progress = false;
        for (unsigned at = 0; at < p->start_context_count; ++at)
            for (unsigned j = 0; j < p->started_count; ++j) {
                Function *f = p->started[j];
                Context *started_in = p->start_contexts[at];
                if (emitted[at][j] || !resolved_task(f) || !step_fits(s, f, started_in)) continue;
                emitted[at][j] = progress = true;
                Label *other = label();
                Ref id = constant(s, site, I64, (int64_t)(j + 1 + STARTED_CONTEXT * (at + 1)));
                emit(s, site, IF_COMPARE, 0, step.slot, id.slot, I64 | (NE << 8))->target = other;
                Function *stepper = generator_step(f);
                Context *context = s->context;
                s->context = started_in;
                Node callee = {.kind = IDENT, .token = stepper->name};
                Node call = {.kind = CALL, .token = site, .a = &callee};
                Ref args[1] = {frame};
                invoke_values(s, &call, stepper, (Ref){0}, args);
                s->context = context;
                jump(s, site, JUMP, 0, done);
                bind_label(s, other);
            }
    }
    bind_label(s, done);
    return true;
}

Ref continuation_resume(Check *s, Node *n, Ref c, Type expected) {
    Program *p = s->program;
    Record *cont = p->continuation;
    Token *site = n->token;
    if (n->b && (n->b->next || n->b->name || n->b->a->kind == SPREAD))
        error(n->b->token, "a continuation is resumed with at most one value");
    if (s->contract || s->comptime_budget || s->unevaluated) unsupported(site, "resuming a continuation here");
    Token *hidden = named_token(site, format("continuation %u", ++resumes));
    Ref copy = reference(slots(s, site, value_slots(cont->type)), cont->type);
    for (int j = 0; j < cont->count; ++j) emit(s, site, COPY, copy.slot + j, c.slot + j, 0, I64);
    Variable *frame = declare(s, hidden, copy, false);
    Ref step = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_STEP)]);
    Ref op = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_OP)]);
    Ref given = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_VALUE)]);
    Ref resumed = constant(s, site, I64, 0);
    if (n->b) {
        resumed = value(s, n->b->a, UNKNOWN);
        int cells = arm_cells(resumed.type);
        if (cells && unqualified(resumed.type) != BOOL && !integer(resumed.type)) {
            Record *r = record(resumed.type);
            if ((unsigned)cells > p->continuation_args)
                unsupported(n->b->token, "a record resume value larger than 6 words or than the operation arguments of this program");
            for (int k = 0; k < cells; ++k) {
                Ref cell = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_ARG + (unsigned)k)]);
                emit(s, site, COPY, cell.slot, cell_word(s, site, reference(resumed.slot + k, r->flat[k])).slot, 0, I64);
            }
            Ref marker = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_OP)]);
            emit(s, site, COPY, marker.slot, constant(s, site, I64, RECORD_RESUME).slot, 0, I64);
            resumed = constant(s, site, I64, (int64_t)r->type);
        } else if (unqualified(resumed.type) == BOOL) resumed = list_word(s, n->b->token, resumed);
        else resumed = convert(s, site, convert(s, n->b->token, resumed, I32, false), I64, false);
    }
    emit(s, site, COPY, given.slot, resumed.slot, 0, I64);
    Label *stepped = label(), *done = label();
    Context *inner = continuation_context(s, site);
    bool fits = false;
    unsigned known = p->start_context_count;
    ++p->resume_count;
    for (unsigned j = 0; j < p->started_count; ++j) {
        fits |= step_fits(s, p->started[j], inner);
        for (unsigned at = 0; at < known; ++at) fits |= step_fits(s, p->started[j], p->start_contexts[at]);
    }
    if (p->started_count && !fits) error(site, "resuming a continuation outside the apply block of its handler");
    Ref returned = reference(slots(s, site, 1), I64);
    emit(s, site, CONSTANT, returned.slot, 0, 0, 0);
    Ref none = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, step.slot, none.slot, I64 | (EQ << 8))->target = done;
    if (p->started_count && p->contexts) {
        Function *d = continuation_dispatcher(s, site);
        Label *local = label();
        emit(s, site, IF_COMPARE, 0, step.slot, constant(s, site, I64, STARTED_CONTEXT).slot, I64 | (LT << 8))->target = local;
        Node target = {.kind = IDENT, .token = hidden};
        Node address = {.kind = ADDRESS_OF, .token = site, .a = &target, .name = hidden};
        Ref args[2] = {value(s, &address, UNKNOWN), step};
        Context *context = s->context;
        s->context = p->dispatch->context;
        Node callee = {.kind = IDENT, .token = d->name};
        Node call = {.kind = CALL, .token = site, .a = &callee};
        invoke_values(s, &call, d, (Ref){0}, args);
        s->context = context;
        jump(s, site, JUMP, 0, stepped);
        bind_label(s, local);
    }
    Ref low = math_op(s, site, BIT_AND, step, constant(s, site, I64, STARTED_CONTEXT - 1));
    for (unsigned j = 0; j < p->started_count; ++j) {
        Function *f = p->started[j];
        if (f->inferred_params) continue;
        Label *other = label();
        Ref id = constant(s, site, I64, j + 1);
        emit(s, site, IF_COMPARE, 0, low.slot, id.slot, I64 | (NE << 8))->target = other;
        if (!step_fits(s, f, inner)) {
            Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
            fail->reasons = 1u << P_INVARIANT;
            fallible(s, fail, PANIC);
            bind_label(s, other);
            continue;
        }
        Function *outer = p->low_step;
        p->low_step = f;
        continuation_step(s, site, f, hidden, inner);
        p->low_step = outer;
        jump(s, site, JUMP, 0, stepped);
        bind_label(s, other);
    }
    bind_label(s, stepped);
    Label *running = label();
    Ref state = field_ref(frame->ref, cont->fields[FRAME_STATE]);
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, state.slot, zero.slot, I64 | (GE << 8))->target = running;
    emit(s, site, COPY, returned.slot, given.slot, 0, I64);
    bind_label(s, running);
    emit(s, site, IF_COMPARE, 0, op.slot, zero.slot, I64 | (EQ << 8))->target = done;
    for (unsigned j = 0; j < p->keeping_count; ++j) {
        Function *arm = p->keeping[j];
        Binding *b = continuation_binding(s, arm->handler_owner);
        Label *other = label();
        Ref id = constant(s, site, I64, j + 1);
        emit(s, site, IF_COMPARE, 0, op.slot, id.slot, I64 | (NE << 8))->target = other;
        if (!b) {
            Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
            fail->reasons = 1u << P_INVARIANT;
            fallible(s, fail, PANIC);
            bind_label(s, other);
            continue;
        }
        Ref args[MAX_ARGS];
        for (int i = 0; i + 1 < arm->count; ++i) {
            Type type = arm->params[i].type ? arm->params[i].type : I64;
            int cells = arm_cells(type), at = arm_cell(arm, i);
            if (!cells) unsupported(arm->params[i].name, "a parameter other than an integer, a bool or a record of them in an arm that keeps its continuation");
            Record *r = !integer(type) && unqualified(type) != BOOL ? record(type) : NULL;
            args[i] = reference(slots(s, site, cells), type);
            for (int k = 0; k < cells; ++k) {
                Ref cell = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_ARG + (unsigned)(at + k))]);
                cell_value(s, site, cell, r ? r->flat[k] : type, args[i].slot + k);
            }
        }
        emit(s, site, COPY, op.slot, zero.slot, 0, I64);
        Ref kept = reference(slots(s, site, value_slots(cont->type)), cont->type);
        for (int i = 0; i < cont->count; ++i) emit(s, site, COPY, kept.slot + i, frame->ref.slot + i, 0, I64);
        args[arm->count - 1] = kept;
        HandlerExit saved;
        enter_handler_binding(s, b, arm->name, &saved);
        Node callee = {.kind = IDENT, .token = arm->name};
        Node call = {.kind = CALL, .token = site, .a = &callee};
        invoke_values(s, &call, arm, (Ref){0}, args);
        leave_handler_arm(s, saved);
        jump(s, site, JUMP, 0, done);
        bind_label(s, other);
    }
    bind_label(s, done);
    if (unqualified(expected) == BOOL) {
        Ref flag = reference(slots(s, site, 1), BOOL);
        emit(s, site, COMPARE, flag.slot, returned.slot, zero.slot, I64 | (NE << 8));
        return flag;
    }
    Record *wanted = !integer(expected) && arm_cells(expected) ? record(expected) : NULL;
    if (wanted) {
        int cells = arm_cells(expected);
        Ref result = reference(slots(s, site, cells), expected);
        for (int k = 0; k < cells; ++k) emit(s, site, COPY, result.slot + k, constant(s, site, wanted->flat[k], 0).slot, 0, wanted->flat[k]);
        Label *skip = label();
        emit(s, site, IF_COMPARE, 0, state.slot, zero.slot, I64 | (GE << 8))->target = skip;
        emit(s, site, IF_COMPARE, 0, op.slot, constant(s, site, I64, RECORD_RESUME).slot, I64 | (NE << 8))->target = skip;
        emit(s, site, IF_COMPARE, 0, given.slot, constant(s, site, I64, (int64_t)wanted->type).slot, I64 | (NE << 8))->target = skip;
        for (int k = 0; k < cells; ++k) {
            Ref cell = field_ref(frame->ref, cont->fields[continuation_slot(p, CONT_ARG + (unsigned)k)]);
            cell_value(s, site, cell, wanted->flat[k], result.slot + k);
        }
        bind_label(s, skip);
        return result;
    }
    return stored_word(s, site, returned, I32);
}

int continuation_queue_field(Check *s, Token *name) {
    Program *p = s->program;
    Record *r = binding_function(s)->handler_owner;
    if (!p->continuation_queue || !r || !r->continuation_cells) return -1;
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].type == p->continuation_queue->type && is(name, r->fields[j].name->text)) return j;
    return -1;
}

static AtomicCell *queue_cell(Check *s, int field, size_t at) {
    Record *r = binding_function(s)->handler_owner;
    return r->continuation_cells[(size_t)field * continuation_stride(s->program) + at];
}

static Ref cell_load(Check *s, Token *site, AtomicCell *cell) {
    Ref v = reference(slots(s, site, 1), I64);
    Instruction *ins = emit(s, site, ATOMIC_OP, v.slot, 0, 0, I64 | (ATOM_LOAD << 8) | (RELAXED << 16));
    ins->cell = cell;
    return v;
}

static void cell_store(Check *s, Token *site, AtomicCell *cell, Ref v) {
    Instruction *ins = emit(s, site, ATOMIC_OP, 0, v.slot, 0, I64 | (ATOM_STORE << 8) | (RELAXED << 16));
    ins->cell = cell;
}

static Ref queue_math(Check *s, Token *site, int op, Ref a, uint64_t b) {
    Ref other = constant(s, site, I64, b);
    Ref v = reference(slots(s, site, 1), I64);
    emit(s, site, MATH, v.slot, a.slot, other.slot, I64 | ((uint64_t)op << 8));
    return v;
}

static void queue_check(Check *s, Token *site, Ref count, int relation, uint64_t limit) {
    Label *fits = label();
    Ref bound = constant(s, site, I64, limit);
    emit(s, site, IF_COMPARE, 0, count.slot, bound.slot, I64 | ((uint64_t)relation << 8))->target = fits;
    Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
    fail->reasons = 1u << P_INDEX;
    fallible(s, fail, PANIC);
    bind_label(s, fits);
}

void continuation_queue_reset(Check *s, Token *site, Record *r, int field) {
    Ref zero = constant(s, site, I64, 0);
    size_t base = (size_t)field * continuation_stride(s->program);
    cell_store(s, site, r->continuation_cells[base + QUEUE_COUNT], zero);
    cell_store(s, site, r->continuation_cells[base + QUEUE_HEAD], zero);
}

Type continuation_list_item(Check *s, int field) {
    return binding_function(s)->handler_owner->state_lists[field];
}

static Ref list_cell(Check *s, Token *site, int field, Ref index, unsigned width, unsigned c) {
    Ref base = reference(slots(s, site, 1), ATOMIC_REF);
    Instruction *address = emit(s, site, ATOMIC_ADDRESS, base.slot, 0, 0, I64);
    address->cell = queue_cell(s, field, QUEUE_ITEMS + c);
    Ref bytes = queue_math(s, site, MUL, index, (uint64_t)width * 8);
    Ref at = reference(slots(s, site, 1), ATOMIC_REF);
    emit(s, site, MATH, at.slot, base.slot, bytes.slot, I64 | ((uint64_t)ADD << 8));
    return at;
}

static Ref list_item_load(Check *s, Token *site, int field, Ref index, Type item) {
    Record *cont = s->program->continuation;
    bool continuation = item == cont->type;
    unsigned width = continuation ? (unsigned)cont->count : 1;
    Ref result = reference(slots(s, site, continuation ? value_slots(cont->type) : 1), continuation ? cont->type : I64);
    for (unsigned c = 0; c < width; ++c) {
        Ref at = list_cell(s, site, field, index, width, c);
        Instruction *ins = emit(s, site, ATOMIC_OP, result.slot + (int)c, 0, 0,
                                I64 | (ATOM_LOAD << 8) | (RELAXED << 16) | ATOMIC_INDIRECT);
        ins->c = at.slot;
    }
    if (continuation) return result;
    if (unqualified(item) == BOOL) {
        Ref zero = constant(s, site, I64, 0);
        int flag = slots(s, site, 1);
        emit(s, site, COMPARE, flag, result.slot, zero.slot, I64 | (NE << 8));
        return reference(flag, BOOL);
    }
    return stored_word(s, site, result, item);
}

static Ref list_word(Check *s, Token *site, Ref v) {
    if (unqualified(v.type) != BOOL) return convert(s, site, v, I64, true);
    Ref word = reference(slots(s, site, 1), I64);
    Label *clear = label();
    emit(s, site, CONSTANT, word.slot, 0, 0, 0);
    jump(s, site, IF_FALSE, v.slot, clear);
    emit(s, site, CONSTANT, word.slot, 0, 0, 1);
    bind_label(s, clear);
    return word;
}

static void list_item_store(Check *s, Token *site, int field, Ref index, Type item, Ref v) {
    Record *cont = s->program->continuation;
    bool continuation = item == cont->type;
    unsigned width = continuation ? (unsigned)cont->count : 1;
    if (!continuation) v = list_word(s, site, v);
    for (unsigned c = 0; c < width; ++c) {
        Ref at = list_cell(s, site, field, index, width, c);
        Ref word = continuation ? field_ref(v, cont->fields[c]) : v;
        Instruction *ins = emit(s, site, ATOMIC_OP, 0, word.slot, 0, I64 | (ATOM_STORE << 8) | (RELAXED << 16) | ATOMIC_INDIRECT);
        ins->c = at.slot;
    }
}

static Ref list_position(Check *s, Token *site, int field, Node *index, Ref *count) {
    *count = cell_load(s, site, queue_cell(s, field, QUEUE_COUNT));
    Ref at = convert(s, index->token, value(s, index, I64), I64, false);
    Label *fits = label(), *fails = label();
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, at.slot, zero.slot, I64 | (LT << 8))->target = fails;
    emit(s, site, IF_COMPARE, 0, at.slot, count->slot, I64 | (LT << 8))->target = fits;
    bind_label(s, fails);
    Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
    fail->reasons = 1u << P_INDEX;
    fallible(s, fail, PANIC);
    bind_label(s, fits);
    Ref head = cell_load(s, site, queue_cell(s, field, QUEUE_HEAD));
    Ref sum = reference(slots(s, site, 1), I64);
    emit(s, site, MATH, sum.slot, head.slot, at.slot, I64 | ((uint64_t)ADD << 8));
    return queue_math(s, site, BIT_AND, sum, QUEUE_CAPACITY - 1);
}

Ref handler_list_index(Check *s, Node *n, int field) {
    Type item = continuation_list_item(s, field);
    if (item == s->program->continuation->type) unsupported(n->token, "indexing a list of continuations");
    if (n->kind != INDEX || !n->b || n->b->next) unsupported(n->token, "this use of a handler list");
    Ref count;
    Ref position = list_position(s, n->token, field, n->b, &count);
    return list_item_load(s, n->token, field, position, item);
}

void handler_list_assign(Check *s, Node *n, int field) {
    Node *place = n->a;
    Type item = continuation_list_item(s, field);
    if (item == s->program->continuation->type) unsupported(place->token, "indexing a list of continuations");
    if (n->kind == ASSIGN && (n->type || n->mode || n->name)) error(place->token, "declaration requires a name or tuple");
    Ref count;
    Ref position = list_position(s, place->token, field, place->b, &count);
    Ref old = n->kind == UPDATE ? list_item_load(s, place->token, field, position, item) : reference(0, item);
    Ref v = convert(s, n->token, assign_operand(s, n, old), item, false);
    list_item_store(s, n->token, field, position, item, v);
}

static Ref list_pop_at(Check *s, Token *site, int field, Node *index, Type item) {
    Ref count;
    Ref at = convert(s, index->token, value(s, index, I64), I64, false);
    count = cell_load(s, site, queue_cell(s, field, QUEUE_COUNT));
    Label *fits = label(), *fails = label();
    Ref zero = constant(s, site, I64, 0);
    emit(s, site, IF_COMPARE, 0, at.slot, zero.slot, I64 | (LT << 8))->target = fails;
    emit(s, site, IF_COMPARE, 0, at.slot, count.slot, I64 | (LT << 8))->target = fits;
    bind_label(s, fails);
    Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
    fail->reasons = 1u << P_INDEX;
    fallible(s, fail, PANIC);
    bind_label(s, fits);
    Ref head = cell_load(s, site, queue_cell(s, field, QUEUE_HEAD));
    Ref first = reference(slots(s, site, 1), I64);
    emit(s, site, MATH, first.slot, head.slot, at.slot, I64 | ((uint64_t)ADD << 8));
    Ref result = list_item_load(s, site, field, queue_math(s, site, BIT_AND, first, QUEUE_CAPACITY - 1), item);
    Ref kept = reference(slots(s, site, value_slots(item)), item);
    for (int k = 0; k < value_slots(item); ++k) emit(s, site, COPY, kept.slot + k, result.slot + k, 0, value_slots(item) > 1 ? I64 : item);
    Ref cur = reference(slots(s, site, 1), I64);
    emit(s, site, COPY, cur.slot, at.slot, 0, I64);
    Ref last = queue_math(s, site, SUB, count, 1);
    Label *loop = label(), *done = label();
    bind_label(s, loop);
    emit(s, site, IF_COMPARE, 0, cur.slot, last.slot, I64 | (GE << 8))->target = done;
    Ref here = reference(slots(s, site, 1), I64);
    emit(s, site, MATH, here.slot, head.slot, cur.slot, I64 | ((uint64_t)ADD << 8));
    Ref next = queue_math(s, site, ADD, here, 1);
    Ref moved = list_item_load(s, site, field, queue_math(s, site, BIT_AND, next, QUEUE_CAPACITY - 1), item);
    list_item_store(s, site, field, queue_math(s, site, BIT_AND, here, QUEUE_CAPACITY - 1), item, moved);
    emit(s, site, COPY, cur.slot, queue_math(s, site, ADD, cur, 1).slot, 0, I64);
    jump(s, site, JUMP, 0, loop);
    bind_label(s, done);
    cell_store(s, site, queue_cell(s, field, QUEUE_COUNT), last);
    return kept;
}

Ref continuation_queue_method(Check *s, Node *n, int field) {
    Token *site = n->name;
    Type item = continuation_list_item(s, field);
    bool continuation = item == s->program->continuation->type;
    if (s->contract || s->comptime_budget || s->unevaluated) unsupported(site, "a handler list here");
    unsigned args = 0;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name || arg->mode || arg->a->kind == SPREAD) error(arg->token, "expected a positional argument");
        ++args;
    }
    Ref count = cell_load(s, site, queue_cell(s, field, QUEUE_COUNT));
    if (is(site, "len")) {
        if (args) error(site, "len takes no arguments");
        return stored_word(s, site, count, I32);
    }
    bool append = is(site, "append"), pop = is(site, "pop");
    if (!append && !pop) unsupported(site, "this method on a handler list");
    if (append ? args != 1 : args > 1) error(site, append ? "append takes one value" : "pop takes at most one index");
    bool front = pop && args;
    if (front && (n->b->a->kind != LITERAL || n->b->a->token->kind != NUMBER || strcmp(n->b->a->token->text, "0")))
        return list_pop_at(s, site, field, n->b->a, item);
    Ref head = cell_load(s, site, queue_cell(s, field, QUEUE_HEAD));
    Ref value_in = {0};
    if (append) {
        value_in = continuation ? continuation_value(s, n->b->a) : convert(s, n->b->token, value(s, n->b->a, item), item, false);
        queue_check(s, site, count, LT, QUEUE_CAPACITY);
    } else queue_check(s, site, count, GT, 0);
    Ref index = head;
    if (append || !front) {
        Ref sum = reference(slots(s, site, 1), I64);
        emit(s, site, MATH, sum.slot, head.slot, count.slot, I64 | ((uint64_t)ADD << 8));
        index = queue_math(s, site, BIT_AND, append ? sum : queue_math(s, site, SUB, sum, 1), QUEUE_CAPACITY - 1);
    }
    Ref result = reference(0, VOID);
    if (append) list_item_store(s, site, field, index, item, value_in);
    else result = list_item_load(s, site, field, index, item);
    cell_store(s, site, queue_cell(s, field, QUEUE_COUNT), queue_math(s, site, append ? ADD : SUB, count, 1));
    if (front) cell_store(s, site, queue_cell(s, field, QUEUE_HEAD), queue_math(s, site, BIT_AND, queue_math(s, site, ADD, head, 1), QUEUE_CAPACITY - 1));
    return result;
}
