#include "check.h"
#include "links.h"
#include "coverage_requirements.h"
#include "trial_check.h"
#include "sim_actions.h"
#include "unit.h"
#include "effects.h"
#include "parallel_loop.h"
#include "context.h"

Ref assign_operand(Check *s, Node *n, Ref old) {
    Token *t = n->token;
    if (old.shape) {
        if (n->kind != ASSIGN) error(t, "a fixed collection cannot change size");
        return fixed_value(s, n->b, old.type, old.shape, ROW_DEFAULT);
    }
    if (n->kind == ASSIGN) return value(s, n->b, old.type);
    if (!n->b && !integer(old.type) && !floating(old.type)) error(t, "increment and decrement require a number");
    if (n->b && !literal(n->b)) old = preserve_operand(s, t, old, n->b);
    Type type = vector_type(old.type) ? vector_scalar(old.type) : record(old.type) ? UNKNOWN : old.type;
    if (!type && n->b && literal(n->b)) {
        type = operation_hint(s, UPDATE_BASE + n->mode, old.type, false);
        if (!type) type = operation_hint(s, n->mode, old.type, false);
    }
    Ref operand = n->b ? value(s, n->b, literal(n->b) ? type : UNKNOWN)
                       : constant(s, t, old.type, floating(old.type) ? bits_real(1.0) : 1);
    Ref result = {0};
    if (record(old.type) && !vector_type(old.type) && !quantity(old.type))
        result = user_operation(s, t, UPDATE_BASE + n->mode, old, operand);
    if (!result.type) result = math_op(s, t, n->mode, old, operand);
    if (result.type == NEVER) error(t, "compound assignment has no success value");
    return convert(s, t, result, old.type, false);
}

static void protect_iteration(Check *s, Token *site, int base, unsigned depth, ListPlace *write) {
    for (Loop *loop = s->loop; loop; loop = loop->outer) {
        ListPlace *path = loop->path;
        if (path && ((path->base == base && depth <= path->count) || borrowed_row(path, base, write)))
            error(site, "cannot resize or replace a list borrowed for iteration");
    }
}

static void write_element(Check *s, Token *t, Ref base, Ref item, int index, unsigned flags, unsigned outcomes) {
    if ((item.type & LIST) || row_record(base.type)) protect_iteration(s, t, base.slot, 1, NULL);
    if (string(base.type)) require_text_access(s, t, base, TEXT_WRITE);
    else if ((base.type & LIST) && string(element(base.type)) &&
             !text_view_type(element(base.type)) && item.text_view)
        error(t, "string view cannot be stored in a whole string list; use copy(view)");
    emit(s, t, MUTATE_BINDING, base.slot, 0, 0, 0);
    Instruction *store = row_record(base.type) ? row_update(s, t, base, SET, item.slot, index, flags) :
                         emit(s, t, SET, base.slot, item.slot, index, list_info(base.type) | flags);
    if (string(base.type) && unqualified(base.type) != STR)
        store->reasons = (1u << E_ENCODING) | (1u << E_MEMORY);
    fallible(s, store, ERROR | outcomes);
}

static void set_element(Check *s, Node *n, Variable *var, bool stream) {
    Node *place = n->a;
    Token *t = place->token;
    Ref base = var->ref;
    if (stream && !stream_type(base.type))
        error(t, "stream requires a list of 32-bit or 64-bit integers or floats");
    if (table_type(base.type)) {
        set_table_entry(s, n, var, base);
        return;
    }
    if (record(base.type) && !vector_type(base.type)) {
        writable(s, var, t, true);
        write_indices(s, n, var, base);
        return;
    }
    if (!sequence(base.type)) error(t, "only list or string elements can be assigned");
    writable(s, var, t, false);
    bool previous = var->borrowed;
    var->borrowed = true;
    bool relative;
    Ref index = index_value(s, place->b, &relative);
    unsigned flags = relative ? RELATIVE : 0;
    Ref old = reference(0, element(base.type));
    bool row = row_record(base.type) != NULL;
    if (row && n->kind == UPDATE) old = row_get(s, t, base, index.slot, flags, true);
    else {
        if (n->kind == UPDATE) old.slot = slots(s, t, 1);
        Opcode access = old.slot ? GET : CHECK_INDEX;
        fallible(s, emit(s, t, access, old.slot, base.slot, index.slot, (row ? LIST : list_info(base.type)) | flags), PANIC);
    }
    Ref item = row && n->kind == ASSIGN ? row_value(s, n->b, old.type) : assign_operand(s, n, old);
    var->borrowed = previous;
    if ((base.type & LIST) && item.text_view) inherit_text_view_origins(&var->ref, item);
    ParallelLoop *parallel = s->instance->function->parallel;
    if (parallel && parallel->output && var->name == parallel->output) {
        if (relative || stream || place->b->kind != IDENT || !is(place->b->token, parallel->index->text) ||
            base.slot != s->instance->arguments || !(base.type & LIST))
            error(t, "parallel store must use the current loop index");
        emit(s, t, MUTATE_BINDING, base.slot, 0, 0, 0);
        emit(s, t, PAR_STORE, base.slot, item.slot, index.slot, base.type);
        return;
    }
    if (var->owner) emit(s, t, MUTATE_BINDING, var->owner->ref.slot, 0, 0, 0);
    write_element(s, t, base, item, index.slot, flags | (stream ? STREAM_STORE : 0), PANIC);
}

void store_value(Check *s, Variable *var, Token *name, Node *source, Ref v) {
    if (string(v.type)) {
        if (var->ref.text_view && !v.text_view && !text_view_type(v.type)) error(name, "reassignment changes a string view binding; use a separate whole string");
        if (v.text_view && var->ref.access != TEXT_READ)
            error(name, "string views are immutable; use copy(view)");
        if (v.text_view && !text_view_type(var->ref.type))
            error(name, "string view cannot replace a whole string binding; use copy(view)");
        if (!v.text_view) {
            var->ref.text_owner = v.text_owner;
            var->ref.text_persistent &= v.text_persistent;
        }
        if (v.text_view) {
            var->ref.text_view = true;
            var->ref.text_local_borrow |= v.text_local_borrow;
            var->ref.text_owner = v.text_owner;
            var->ref.text_epoch = v.text_epoch;
            var->ref.text_origins = v.text_origins;
        }
    }
    if (v.contains_views || var->ref.contains_views) {
        var->ref.contains_views = v.contains_views;
        var->ref.text_local_borrow |= v.text_local_borrow;
        var->ref.text_owner = v.text_owner;
        var->ref.text_epoch = v.text_epoch;
        var->ref.text_origins = v.text_origins;
    }
    if (pointer_type(v.type)) pointer_binding(s, name, var, v);
    if (source && s->loans && !var->owner && !var->path && !var->collection)
        track_view(s, var, captured_views(s, source, v));
    if (var->row_layout) {
        v = layout_binding(s, name, source, v, var->row_layout);
        source = NULL;
    }
    if (var->owner) {
        store_field(s, name, var->owner, var->owner->ref, var->ref, v);
        if (borrowed_record(var->owner->ref.type)) check_borrowed(s, name, var->owner->ref);
        return;
    }
    if (var == s->receiver && is_constructor(s->instance->function))
        error(name, "initialize the fields of this in the constructor");
    if (linear(v.type)) {
        move_resource(s, name, v);
        emit(s, name, COPY, var->ref.slot, v.slot, 0, v.type);
        acquire_resource(s, name, var->ref, false);
        return;
    }
    if (var->path) {
        ListPlace place = *var->path;
        place.borrowed = place.root->borrowed;
        if (row_record(var->collection_type)) writable(s, place.root, name, false);
        mutate_list(s, name, &place, SET, v.slot, var->index, var->column * ROW_COLUMN, ERROR);
        return;
    }
    if (var->collection) {
        Ref base = reference(var->collection, var->collection_type);
        if (table_type(base.type)) {
            set_table_value(s, name, base, var->index, v);
            return;
        }
        base.access = var->collection_access;
        write_element(s, name, base, v, var->index, var->column * ROW_COLUMN, 0);
        return;
    }
    int alias = 0;
    if (large_value(v.type) && source && stored_type(s, source)) {
        while (source->kind == FIELD) source = source->a;
        Variable *other = source->kind == IDENT ? lookup(s, source->token, false) : NULL;
        if (other && other->owner) other = other->owner;
        if (other && other->borrowed) error(name, "cannot alias a list during iteration, use copy");
        if (other) alias = other->collection ? other->collection : other->ref.slot;
    }
    emit(s, name, COPY, var->ref.slot, v.slot, 0, v.type)->persistent_owner_copy = true;
    emit(s, name, WRITE_BINDING, var->ref.slot, alias, 0, 0);
}

Ref assignment_base(Check *s, Node *n, Variable **root) {
    Token *path[MAX_DEPTH];
    int count = 0;
    while (n->kind == FIELD) {
        if (count == MAX_DEPTH) error(n->token, "assignment path too deep");
        path[count++] = n->name;
        n = n->a;
    }
    if (n->kind != IDENT) error(n->token, "field assignment requires a named receiver");
    if (s->receiver && lookup(s, n->token, false) == s->receiver) *root = s->receiver;
    else *root = lookup(s, n->token, true);
    if (row_record((*root)->collection_type)) unsupported(n->token, "nested mutation of a borrowed row");
    writable(s, *root, n->token, true);
    Ref target = (*root)->ref;
    if (count && *root == s->receiver) {
        target = field_value(s, target, path[--count]);
        read_field(s, path[count], target);
    }
    while (count) target = field_value(s, target, path[--count]);
    return target;
}

ListPlace list_place(Check *s, Node *receiver, ListUse use) {
    ListPlace place = {0};
    Node *indices[MAX_LIST_DEPTH];
    unsigned count = 0;
    while (receiver->kind == INDEX) {
        if (count == MAX_LIST_DEPTH) error(receiver->token, "assignment path too deep");
        indices[count++] = receiver;
        receiver = receiver->a;
    }
    place.receiver = receiver;
    if (row_list_member(s, receiver)) row_list_place(s, receiver, &place, use);
    else if (receiver->kind == FIELD) {
        if (use == LIST_ITERATE || table_type(stored_type(s, receiver))) {
            Node *base = receiver;
            while (base->kind == FIELD) base = base->a;
            place.root = lookup(s, base->token, false);
            place.target = value(s, receiver, UNKNOWN);
        } else place.target = assignment_base(s, receiver, &place.root);
        place.object = place.root;
    } else {
        if (receiver->kind != IDENT) error(receiver->token, "mutating method requires a named list");
        place.root = lookup(s, receiver->token, true);
        place.target = place.root->ref;
        if (use != LIST_ITERATE && !table_type(place.target.type))
            writable(s, place.root, receiver->token, use == LIST_RESIZE);
    }
    Variable *root = place.root;
    place.borrowed = root->borrowed;
    bool projection = root->collection && table_type(root->collection_type);
    if (table_type(place.target.type)) {
        if (!count) error(receiver->token, "expected an indexed dictionary");
        if (use != LIST_ITERATE) writable(s, root, receiver->token, false);
        Node *step = indices[--count];
        root->borrowed = true;
        place.entry = table_entry(s, step->token, place.target, step->b, 0);
    } else if (projection) {
        Ref table = reference(root->collection, root->collection_type);
        place.entry = table_entry(s, receiver->token, table, NULL, root->index);
    }
    if (place.entry) place.target = place.entry->original;
    if (row_record(root->collection_type)) unsupported(receiver->token, "nested list mutation through a row");
    if (count >= list_depth(place.target.type) || view_list(place.target.type))
        error(receiver->token, "expected a mutable list at this index");
    place.base = place.target.slot;
    unsigned prefix = root->path ? root->path->count : 0;
    place.count = count + (root->collection && !projection) + prefix;
    if (place.count >= MAX_LIST_DEPTH) error(receiver->token, "assignment path too deep");
    if (place.count || use != LIST_RESIZE || place.entry) root->borrowed = true;
    if (place.count) place.indices = slots(s, receiver->token, (int)place.count);
    int dst = place.indices;
    if (root->collection && !projection) {
        if (root->path) {
            place.row = root->path->row;
            place.entry = root->path->entry;
            place.object = root->path->object;
            place.receiver = root->path->receiver;
        }
        place.base = root->path ? root->path->base : root->collection;
        if (prefix) {
            place.relative = root->path->relative;
            for (unsigned j = 0; j < prefix; ++j)
                emit(s, receiver->token, COPY, dst++, root->path->indices + (int)j, 0, I64);
        }
        emit(s, receiver->token, COPY, dst++, root->index, 0, I64);
        place.target = value(s, receiver, UNKNOWN);
    }
    while (count) {
        Node *step = indices[--count];
        bool relative;
        Ref index = index_value(s, step->b, &relative);
        if (relative) place.relative |= 1u << (dst - place.indices);
        emit(s, step->token, COPY, dst, index.slot, 0, I64);
        Ref next = reference(slots(s, step->token, 1), element(place.target.type));
        unsigned info = list_info(place.target.type) | (relative ? RELATIVE : 0);
        fallible(s, emit(s, step->token, GET, next.slot, place.target.slot, dst++, info), PANIC);
        place.target = next;
    }
    return place;
}

void mutate_list(Check *s, Token *t, ListPlace *place, Opcode kind, int a, int b, unsigned flags, unsigned outcomes) {
    Variable *root = place->root;
    protect_iteration(s, t, place->base, place->count + (kind == SET), place);
    root->borrowed = place->borrowed;
    Variable *owner = place->object ? place->object : root->owner ? root->owner : root;
    if ((!root->collection || place->object) && owner->ref.slot != place->base)
        emit(s, t, MUTATE_BINDING, owner->ref.slot, 0, 0, 0);
    emit(s, t, MUTATE_BINDING, place->base, 0, 0, 0);
    uint64_t path = place->count | (place->relative << 8);
    bool output = kind == POP || kind == REMOVE;
    Instruction *op = row_record(place->target.type) ?
                      row_update(s, t, place->target, kind, a, b, flags) :
                      emit(s, t, kind, output ? a : place->base, output ? place->base : a, b,
                           list_info(place->target.type) | flags | (path << 32));
    op->c = place->indices;
    if (path) {
        op->reasons |= 1u << P_INDEX;
        outcomes |= ERROR | PANIC;
    }
    if (outcomes) fallible(s, op, outcomes);
    if (path && row_record(place->target.type)) {
        uint64_t parent = (place->count - 1) | ((place->relative & ((1u << (place->count - 1)) - 1)) << 8);
        unsigned relative = place->relative & (1u << (place->count - 1)) ? RELATIVE : 0;
        Instruction *store = emit(s, t, SET, place->base, place->target.slot, place->indices + (int)place->count - 1,
                                  list_info(place->target.type + LIST_LEVEL) | relative | (parent << 32));
        if (parent) store->c = place->indices;
        store->reasons |= 1u << P_INDEX;
        fallible(s, store, ERROR | PANIC);
    }
    if (place->entry) store_entry(s, t, place->entry);
    if (place->row) store_row_list(s, t, place);
    if (s->program->has_invariants && place->object) check_mutation(s, t, place->object, place->receiver);
}

static void set_nested(Check *s, Node *n, bool stream) {
    Node *target = n->a;
    Token *t = target->token;
    ListPlace place = list_place(s, target->a, LIST_ASSIGN);
    if (stream && !stream_type(place.target.type))
        error(t, "stream requires a list of 32-bit or 64-bit integers or floats");
    bool relative;
    Ref index = index_value(s, target->b, &relative);
    unsigned flags = relative ? RELATIVE : 0;
    Ref old = reference(n->kind == ASSIGN ? 0 : slots(s, t, 1), element(place.target.type));
    if (row_record(place.target.type)) {
        if (old.slot) old = row_get(s, t, place.target, index.slot, flags, true);
        else fallible(s, emit(s, t, CHECK_INDEX, 0, place.target.slot, index.slot, LIST | flags), PANIC);
    } else {
        Opcode access = old.slot ? GET : CHECK_INDEX;
        fallible(s, emit(s, t, access, old.slot, place.target.slot, index.slot, list_info(place.target.type) | flags), PANIC);
    }
    Ref item = assign_operand(s, n, old);
    inherit_text_view_origins(&place.root->ref, item);
    mutate_list(s, t, &place, SET, item.slot, index.slot, flags | (stream ? STREAM_STORE : 0), ERROR | PANIC);
}

static void assign_field(Check *s, Node *n) {
    if (assign_row_member(s, n)) return;
    Variable *var;
    Ref base = assignment_base(s, n->a->a, &var);
    if (pool_layout(base.type)) {
        pool_write(s, n, base);
        return;
    }
    if (write_member(s, n, var, base)) {
        if (s->program->has_invariants && n->a->a->kind == FIELD)
            check_mutation(s, n->token, var, n->a->a);
        return;
    }
    Ref dest = field_value(s, base, n->a->name);
    if (n->kind == UPDATE && var == s->receiver && base.slot == var->ref.slot && base.type == var->ref.type)
        read_field(s, n->a->name, dest);
    Instruction *before = s->instance->last;
    Ref v = assign_operand(s, n, dest);
    if (v.type >= 256 && n->kind == ASSIGN && !(var == s->receiver && is_constructor(s->instance->function)))
        protect_results(s, before, v, dest);
    store_field(s, n->token, var, base, dest, v);
    if (borrowed_record(var->ref.type)) check_borrowed(s, n->token, var->ref);
    if (s->program->has_invariants) check_mutation(s, n->token, var, n->a);
}

static void indexed_assignment(Check *s, Node *n, bool stream) {
    Node *place = n->a;
    Variable *target = place->a->kind == IDENT ? lookup(s, place->a->token, false) : NULL;
    if (target && view_list(target->ref.type) && callable_view_rule(list_leaf(target->ref.type)) && !target->immutable) {
        set_view(s, n, target);
        return;
    }
    if (place->a->kind == INDEX || (target && target->collection && (target->ref.type & LIST)) ||
        row_list_member(s, place->a)) {
        set_nested(s, n, stream);
        return;
    }
    if (place->a->kind == FIELD) {
        if (!stream && table_type(stored_type(s, place->a))) {
            Node *base = place->a;
            while (base->kind == FIELD) base = base->a;
            Variable *owner = lookup(s, base->token, false);
            set_table_entry(s, n, owner, value(s, place->a, UNKNOWN));
            return;
        }
        Variable *root;
        Ref base = assignment_base(s, place->a, &root);
        Variable field = {.ref = base, .owner = root, .name = place->a->name};
        set_element(s, n, &field, stream);
        if (s->program->has_invariants) check_mutation(s, n->token, root, place->a);
        return;
    }
    if (place->a->kind != IDENT) error(place->token, "expected a named assignment target");
    set_element(s, n, lookup(s, place->a->token, true), stream);
}

Ref stream_store(Check *s, Node *n) {
    Token *name = n->a->token;
    Node *arg = n->b;
    if (!arg || !arg->next || arg->next->next || arg->name || arg->next->name ||
        arg->mode || arg->next->mode || arg->a->kind != INDEX)
        error(name, "stream(xs[i], x) requires an indexed destination and a value");
    if (s->contract) error(name, "contract requires a pure expression");
    Node store = {.kind = ASSIGN, .token = name, .a = arg->a, .b = arg->next->a};
    indexed_assignment(s, &store, true);
    return reference(0, VOID);
}

static void assignment(Check *s, Node *n) {
    Node *place = n->a;
    if (place->kind == TUPLE) {
        if (n->kind != ASSIGN || n->type) error(place->token, "invalid tuple assignment");
        assign_tuple(s, n);
        return;
    }
    if (indirect_field(place)) {
        pointer_assign(s, n);
        return;
    }
    if (place->kind == FIELD) {
        if (n->kind == ASSIGN && n->mode) error(place->token, "declaration requires a name or tuple");
        assign_field(s, n);
        return;
    }
    if (place->kind == INDEX && s->program->continuation_queue && place->a->kind == IDENT && !lookup(s, place->a->token, false)) {
        int list = continuation_queue_field(s, place->a->token);
        if (list >= 0) {
            handler_list_assign(s, n, list);
            return;
        }
    }
    if (place->kind == INDEX) {
        if (n->kind == ASSIGN && n->mode) error(place->token, "declaration requires a name or tuple");
        indexed_assignment(s, n, false);
        return;
    }
    if (place->kind != IDENT) error(place->token, "invalid assignment target");
    Token *name = place->token;
    bool update = n->kind == UPDATE;
    if (is(name, "_")) {
        if (update || n->mode || n->type) error(name, "invalid discard pattern");
        Ref v = expression(s, n->b, UNKNOWN);
        if (linear(v.type)) error(name, "cannot discard a linear value");
        return;
    }
    Variable *var = lookup(s, name, update);
    Type declared = concrete_type(s, name, n->type);
    if (var && pool_layout(var->ref.type)) error(name, "a pool must keep its original storage");
    uint32_t shape = n->bound ? fixed_length(s, n->bound) : 0;
    if (shape && n->text_access == TEXT_GROW) error(name, "a fixed string cannot grow");
    if (n->row_layout && var) error(name, "a layout annotation requires a new binding");
    bool split = n->name && is(n->name, "scalar");
    if (split && var) error(name, "scalar requires a new local");
    if (n->name) {
        if (var && !var->released) error(name, "cannot pin an existing binding, declare a new variable");
        var = NULL;
    }
    if (!var) {
        if (!n->mode && binding_function(s)->explicit_locals)
            error(name, "implicit declaration of '%s', use let or mut throughout this function", name->text);
        if (!update && reverse_iterator_expression(n->b)) {
            bind_reverse_iterator(s, n);
            return;
        }
        if (!update && n->b->kind == GENERATOR) {
            bind_range_generator(s, n);
            return;
        }
        if (!update && bind_paused_generator(s, n, name)) return;
        if (!n->name && !n->row_layout && s->program->has_views && bind_view(s, n, declared)) return;
        if (n->b->kind == CALL && n->b->a->kind == IDENT && bind_pool(s, n, declared)) return;
        if (!declared) declared = collection_hint(s, n);
        Ref v = shape ? fixed_value(s, n->b, declared, shape, n->row_layout) :
                n->row_layout ? row_initializer(s, n->b, declared, n->row_layout) : value(s, n->b, declared);
        if (!shape && declared) v.shape = 0;
        else if (!shape && v.shape && n->b->kind != CALL) v = fixed_copy(s, name, v, v.shape);
        int dst = slots(s, name, value_slots(v.type));
        Ref binding = v;
        if (pointer_type(v.type) && !(declared & RESTRICT_POINTER)) binding.type &= ~RESTRICT_POINTER;
        binding.slot = dst;
        var = declare_local(s, name, binding, n->mode == 1 || n->mode == 3, split ? NULL : n->name);
        if (split) scalar_binding(s, var);
        var->explicit_mut = n->mode == 2;
        var->row_layout = v.shape ? 0 : n->row_layout;
        if (string(binding.type)) {
            if (v.text_view && n->text_access) error(name, "string views are immutable; use copy(view)");
            if (v.text_view && declared && !text_view_type(declared))
                error(name, "string view cannot initialize a whole string binding; use a view type or copy(view)");
            if ((n->mode == 3 || (var->immutable && n->mode != 1)) && n->text_access)
                error(name, "constant string cannot be mutable or growable");
            var->ref.access = v.text_view ? TEXT_READ :
                              declared || var->immutable || v.shape ? n->text_access : TEXT_GROW;
            if (var->ref.access != TEXT_READ) var->ref.known = false;
        }
        store_value(s, var, name, v.shape ? NULL : n->b, v);
        return;
    }
    if (!update && n->mode) error(name, "cannot redeclare '%s'", name->text);
    if (s->program->has_views && rebind_view(s, n, var)) return;
    if (declared && (declared != var->ref.type || shape != var->ref.shape ||
                     (string(declared) && n->text_access != var->ref.access)))
        error(name, "reassignment changes the binding type");
    unsigned write_before_operands = var->written_at;
    writable(s, var, name, true);
    Ref old = var->ref;
    if (old.shape) {
        Ref input = assign_operand(s, n, old);
        store_value(s, var, name, NULL, input);
        return;
    }
    if (string(old.type) && !var->collection && !var->owner) {
        unsigned write = var->written_at;
        var->written_at = write_before_operands;
        bool grew = text_update(s, n, var);
        var->written_at = grew ? ++s->write_clock : write;
        if (grew) return;
    }
    if (update && var->collection) old = value(s, place, UNKNOWN);
    Instruction *before = s->instance->last;
    Ref v;
    if (!update && !var->column && row_record(var->collection_type)) v = row_value(s, n->b, old.type);
    else if (!update && var->row_layout) v = row_initializer(s, n->b, old.type, var->row_layout);
    else v = assign_operand(s, n, old);
    if (v.type >= 256 && !update && !var->output && !var->collection &&
        !(var->owner && is_constructor(s->instance->function)))
        protect_results(s, before, v, var->ref);
    store_value(s, var, name, update ? NULL : n->b, v);
}

static bool static_view(Check *s, Node *n, Type expected) {
    if (n->kind != IDENT || !callable_view_rule(expected)) return false;
    Variable *v = lookup(s, n->token, false);
    if (!v || v->ref.type != expected) return false;
    Receivers *owners = view_owners(s, v);
    if (!owners) return false;
    for (int j = 0; j < owners->count; ++j) {
        Record *r = record(owners->items[j].type);
        if (owners->items[j].pointer || !r || !r->callable || r->count) return false;
    }
    return true;
}

static bool callable_name(Check *s, Node *n) {
    if (n->kind != IDENT) return false;
    Variable *v = lookup(s, n->token, false);
    return v && record(v->ref.type) && record(v->ref.type)->callable;
}

static Ref owned_result(Check *s, Token *t, Ref result, Type declared) {
    Record *r = record(result.type);
    if (!r || !r->callable || !r->count) return convert(s, t, result, declared, false);
    require_type(s, callable_view_rule(declared), result.type, t);
    if (s->returned && s->instance->result != result.type)
        error(t, "a function that returns a lambda with captures must return that lambda on every path");
    s->instance->result = result.type;
    return result;
}

static bool return_statement(Check *s, Node *n) {
    if (s->inline_end) return inline_return(s, n);
    if (s->yielding) return generator_return(s, n);
    if (s->resumable) return resumable_return(s, n);
    Function *f = s->instance->function;
    if (n->kind == BECOME) tail_position(s, n);
    if (updates_receiver(f)) {
        if (n->a) {
            Ref exit = expression(s, n->a, UNKNOWN);
            if (exit.type != NEVER)
                error(n->token, is_constructor(f) ? "a constructor cannot return a value" :
                                                   "a mutating member cannot return a value");
        } else finish_receiver(s, n->token);
        return true;
    }
    Type expected = declared_result(s->instance);
    // An invariant generic union result solved by the principal join is
    // also a contextual type for a partial variant constructor. The
    // following ordinary layout check still validates the exact result.
    Record *inferred = record(s->instance->seed_result);
    if (!expected && inferred && inferred->tag_type && inferred->application && !inferred->application->open)
        expected = s->instance->seed_result;
    if (n->kind == BECOME) s->becoming = n->a;
    bool owned = n->a && callable_view_rule(expected) && !(f->receiver && f->receiver->callable) &&
                 (n->a->kind == LAMBDA || n->a->kind == CALL || callable_name(s, n->a));
    Ref result = n->a && static_view(s, n->a, expected) ? lookup(s, n->a->token, true)->ref :
                 n->a ? expression(s, n->a, owned ? UNKNOWN : expected) : reference(0, VOID);
    if (owned) result = owned_result(s, n->token, result, expected);
    else if (record(s->instance->result) && record(s->instance->result)->callable && result.type != NEVER &&
             result.type != s->instance->result)
        error(n->token, "a function that returns a lambda with captures must return that lambda on every path");
    if (n->kind == BECOME) {
        s->becoming = NULL;
        tail_transfer(s, n, result);
    }
    if (result.type == NEVER) return true;
    if (result.text_local_borrow)
        error(n->token, "a string view cannot escape its local owner; return copy(view) or borrow from a caller parameter");
    if (pointer_type(result.type) || borrowed_record(result.type)) pointer_return(s, n->token, result);
    if (record(result.type) && record(result.type)->scoped_worker)
        error(n->token, "a thread borrowing a stack atomic cannot escape its owner");
    if (record(result.type) && record(result.type)->task)
        error(n->token, "a task cannot escape its scheduler");
    if (record(result.type) && record(result.type)->view_capture)
        error(n->token, "a lambda that captures a function value or dynamic view borrows it, so it cannot be returned");
    if (named_result(f)) {
        if (n->a && result.type == VOID) error(n->token, "missing return value");
        finish_results(s, n->token, n->a ? result : (Ref){0});
        return true;
    }
    if (record(result.type) && record(result.type)->capability)
        error(n->token, "a scoped capability cannot escape its owner");
    if (captures_block_context(s, result.type))
        error(n->token, "a function value cannot leave the apply block that created it");
    if (s->guards) check_escape(s, n->token, result.type, result.slot);
    if (result.type == VOID) {
        if (expected && expected != VOID) error(n->token, "missing return value");
        s->bare_return = true;
    } else {
        if (f->test) error(n->token, "test cannot return a value");
        if (f->result_access) require_text_access(s, n->token, result, f->result_access);
        if (string(result.type) || result.contains_views) {
            s->instance->result_text_view |= result.text_view;
            int slot = 1;
            for (int j = 0; j < f->count && j < 64; ++j) {
                if (slot == result.text_owner) s->instance->text_result_aliases |= UINT64_C(1) << j;
                for (TextViewOrigin *at = result.text_origins; at; at = at->next)
                    if (slot == at->owner) s->instance->text_result_aliases |= UINT64_C(1) << j;
                slot += value_slots(s->instance->args[j]);
            }
        }
        s->returned = true;
        if (s->instance->seed_result) {
            s->return_bounds.representation = type_validate_principal_return(s->instance->seed_result,
                result.type, s->return_bounds.representation, n->token);
        } else type_add_lower_bound(&s->return_bounds, result.type, n->token);
        if (!s->instance->result) s->instance->result = s->return_bounds.representation;
    }
    if (s->returned && s->bare_return) error(n->token, "missing value on a return path");
    check_postconditions(s, result);
    move_resource(s, n->token, result);
    Instruction *finish = emit(s, n->token, FINISH, 0, result.slot, 0, result.type);
    if (n->kind == BECOME) finish->tail = TAIL_RESULT;
    return true;
}

Ref loop_limit(Check *s, Node *bound, bool *bounded) {
    if (!bound) return (Ref){0};
    Ref cap = value(s, bound, I64);
    *bounded |= cap.known;
    int dst = slots(s, bound->token, 1);
    emit(s, bound->token, COPY, dst, cap.slot, 0, I64);
    return reference(dst, I64);
}

void charge_iteration(Check *s, Node *bound, Ref remaining, bool count_work) {
    if (count_work && s->context) charge_work(s, s->loop->node->token);
    if (!bound) return;
    Token *t = bound->token;
    Label *available = label();
    Ref zero = constant(s, t, I64, 0);
    Ref positive = compare(s, t, GT, remaining, zero);
    jump(s, t, IF_TRUE, positive.slot, available);
    bool recoverable = s->instance->function->reason_mask & (1u << E_LONG);
    Instruction *fail = emit(s, t, FAIL, 0, 0, 0, 0);
    fail->reasons = 1u << (recoverable ? E_LONG : P_LOOP);
    fallible(s, fail, recoverable ? ERROR : PANIC);
    bind_label(s, available);
    Ref one = constant(s, t, I64, 1);
    emit(s, t, MATH, remaining.slot, remaining.slot, one.slot, I64 | (SUB << 8));
}

static bool loop(Check *s, Node *n) {
    Token *t = n->token;
    Variable *scope = s->vars;
    if (n->a) {
        if (n->a->kind != ASSIGN && n->a->kind != UPDATE && n->a->kind != EVAL)
            error(n->a->token, "invalid for initializer");
        statement(s, n->a);
    }
    bool bounded = false;
    Ref remaining = loop_limit(s, n->bound, &bounded);
    Loop loop = {.step = label(), .end = label(), .node = n, .outer = s->loop, .scope = s->vars,
                 .entry_clock = s->write_clock, .remaining = remaining.slot};
    Label *start = label();
    start->alignment = n->alignment;
    start->bounded_loop = bounded;
    loop_header(s, &loop, start);
    start->unroll = n->unroll;
    start->peel = (uint16_t)n->peel;
    start->interleave = n->interleave;
    start->first_slot = (uint16_t)s->instance->slots;
    if (loop_directive(start)) s->instance->last->token = t;
    s->loop = &loop;
    invariants(s, n);
    bool unconditional = true;
    if (n->b) {
        Ref cond = branch_condition(s, t, IF_FALSE, n->b, loop.end, 0);
        unconditional = cond.known && cond.bits;
    }
    charge_iteration(s, n->bound, remaining, true);
    checked_branch(s, n->b, n->d, true);
    bind_label(s, loop.step);
    if (n->c) {
        if (n->c->kind != ASSIGN && n->c->kind != UPDATE && n->c->kind != EVAL)
            error(n->c->token, "invalid for step");
        if (n->c->kind == ASSIGN && n->c->a->kind == IDENT && !lookup(s, n->c->a->token, false))
            error(n->c->token, "for step cannot introduce a binding");
        statement(s, n->c);
    }
    jump(s, t, JUMP, 0, start);
    start->past_slot = (uint16_t)s->instance->slots;
    if (loop.motion) check_motion(s, &loop);
    bind_label(s, loop.end);
    finish_text_view_loop(&loop);
    s->loop = loop.outer;
    leave(s, scope);
    return unconditional && !loop.breaks;
}

static bool lower_statement(Check *s, Node *n) {
    Token *t = n->token;
    switch (n->kind) {
    case GOTO:
        checked_goto(s, n);
        return true;
    case UNSWITCH: {
        Node *previous = s->switching;
        s->switching = n;
        bool done = statement(s, n->b);
        s->switching = previous;
        return done;
    }
    case PARALLEL_LOOP: check_parallel(s, n); return false;
    case ATOMIC_DECL:
        declare_atomic(s, n);
        return false;
    case THREAD_SCOPE: return thread_scope(s, n);
    case APPLY: return apply_context(s, n);
    case SELECTION_BLOCK: return selection_block(s, n);
    case ENCODING_BLOCK: return encoding_block(s, n);
    case CPU_DISPATCH: {
        bool complete;
        cpu_region(s, n, UNKNOWN, &complete);
        return complete;
    }
    case BLOCK: {
        if (n->mode) return labelled_block(s, n);
        Variable *scope = s->vars;
        bool exit = false;
        for (Node *child = n->a; child; child = child->next) {
            if (exit) error(child->token, "unreachable statement");
            exit = statement(s, child);
        }
        leave(s, scope);
        return exit;
    }
    case ASSIGN: case UPDATE:
        if (s->program->continuation && n->a->kind == IDENT && !lookup(s, n->a->token, false)) {
            int field = continuation_field(s, n->a->token);
            if (field >= 0) {
                continuation_store(s, n, field);
                return false;
            }
        }
        if (!n->name && n->kind == ASSIGN && bind_fuel(s, n)) return false;
        assignment(s, n);
        return false;
    case RELEASE:
        release_pin(s, lookup(s, n->name, false), n->name, true);
        return false;
    case IF: {
        if (simulation_excluded(s, n->a)) return n->c && statement(s, n->c);
        if (n->mode) {
            Ref choice = comptime_value(s, n->a, BOOL);
            Node *selected = choice.bits ? n->b : n->c;
            return selected && statement(s, selected);
        }
        Label *other = label(), *done = label();
        bool cold_yes = n->preference < 0;
        bool cold_no = n->preference > 0 && n->c;
        if (cold_yes) {
            Label *yes = label();
            yes->detached = other->resume = true;
            branch_condition(s, t, IF_TRUE, n->a, yes, n->preference);
            jump(s, t, JUMP, 0, other);
            s->instance->last->imm = 1;
            bind_label(s, yes);
            s->instance->last->token = t;
        } else {
            branch_condition(s, t, IF_FALSE, n->a, other, n->preference);
        }
        Instruction *test = s->instance->last;
        if (s->instance->pointers && s->instance->pointers->links) pool_branch(s, n->a, true);
        bool yes = checked_branch(s, n->a, n->b, true);
        jump(s, t, JUMP, 0, done);
        if (!cold_yes && !cold_no && !compound_condition(n->a) &&
            test->op == IF_FALSE && test->target == other && test->fixed_condition) {
            Instruction *end = s->instance->last;
            end->fixed_condition = true;
            end->paired_branch = test;
            test->paired_branch = end;
        }
        if (cold_no) {
            other->detached = done->resume = true;
            s->instance->last->imm = 1;
        }
        bind_label(s, other);
        if (cold_no) s->instance->last->token = t;
        if (s->instance->pointers && s->instance->pointers->links) pool_branch(s, n->a, false);
        bool no = n->c && checked_branch(s, n->a, n->c, false);
        if (cold_no) jump(s, t, JUMP, 0, done);
        bind_label(s, done);
        return yes && no;
    }
    case FOR: case WHILE: return loop(s, n);
    case EACH:
        if (!iterate_stored_generator(s, n) && !iterate_paused_generator(s, n) && !iterate_yielding_call(s, n))
            each(s, n, UNKNOWN);
        return false;
    case BREAK: case CONTINUE:
        if (!s->loop) error(t, "'%s' outside a loop", t->text);
        Loop *target = s->loop;
        while (n->kind == BREAK && target->clause && target->outer) target = target->outer;
        for (Variable *v = s->vars; v && v != target->scope; v = v->next) {
            if (linear(v->ref.type)) emit(s, t, END_BINDING, v->ref.slot, 0, 0, 0);
            if (s->instance->pointers && s->instance->pointers->links) drop_pool(s, t, v);
        }
        if (n->kind == BREAK) {
            for (Loop *loop = s->loop; loop != target->outer; loop = loop->outer) loop->breaks = true;
            invariants(s, target->node);
        }
        if (s->guards) leave_context(s, t, true);
        jump(s, t, JUMP, 0, n->kind == BREAK ? target->end : s->loop->step);
        return true;
    case RETURN: case BECOME: return return_statement(s, n);
    case PRECHECK: return precheck(s, n);
    case ASSERT:
        if (n->mode == 2) {
            if (!comptime_value(s, n->a, BOOL).bits) error(t, "comptime assertion failed");
            return false;
        }
        check_clause(s, n, P_ASSERT);
        if (!n->mode) checked_separation(s, n->a);
        return false;
    case OBJECTIVE:
        coverage_statement(s, n);
        return false;
    case PROPERTY: case ASSUME: case EVENT: case NOTE: case PIN_CASE:
        trial_statement(s, n);
        return false;
    case EVAL: {
        if (coverage_statement(s, n->a)) return false;
        if (pausable_call(s, n->a) || inline_aborting_call(s, n->a)) return false;
        Instruction *before = s->instance->last;
        Ref v = expression(s, n->a, UNKNOWN);
        if (linear(v.type)) {
            if (n->a->kind == SPAWN) {
                defer_task(s, t, v);
                return false;
            }
            if ((n->a->kind == METHOD || n->a->kind == CALL) && hold_thread(s, t, v)) return false;
            error(t, "cannot discard a linear value");
        }
        if (v.type != VOID && v.type != NEVER && (n->a->kind == CALL || n->a->kind == METHOD))
            record_discard(n->a, before ? before->next : s->instance->first);
        return v.type == NEVER;
    }
    case MATCH: {
        bool exits;
        match(s, n, UNKNOWN, &exits);
        return exits;
    }
    default: error(t, "invalid statement");
    }
}

bool statement(Check *s, Node *n) {
    if (++s->program->analysis_depth > MAX_DEPTH * 4)
        error(n->token, "combined call and statement nesting too deep");
    Node *outer = s->jump_region;
    ReceiverRange range = s->receivers;
    s->receivers.expression = NULL;
    if (s->jumps && n->kind != BLOCK && n->kind != IF && n->kind != GOTO &&
        n->kind != FOR && n->kind != EACH && n->kind != WHILE && n->kind != UNSWITCH &&
        (n->kind != MATCH || !n->type)) s->jump_region = n;
    bool rebind = s->rebind_borrows;
    ListTemporary *outer_temporaries = s->list_temporaries;
    ++s->statement_depth;
    s->rebind_borrows = s->statement_depth == 2 && n->kind == ASSIGN &&
                        !s->jumps && !s->loop && !s->handler && !s->guards;
    Variable *before = s->vars;
    bool exits = lower_statement(s, n);
    for (Variable **link = &s->vars; *link && *link != before;)
        if ((*link)->paused_copy) *link = (*link)->next;
        else link = &(*link)->next;
    // A used but unbound removal result owns the selected allocation
    // only within this statement. This compiler-only marker is stripped
    // along with named binding lifetime markers before code generation.
    while (s->list_temporaries != outer_temporaries) {
        ListTemporary *temporary = s->list_temporaries;
        if (!exits) emit(s, n->token, END_BINDING, temporary->slot, 0, 0, 0);
        s->list_temporaries = temporary->next;
    }
    --s->statement_depth;
    s->rebind_borrows = rebind;
    s->receivers = range;
    s->jump_region = outer;
    --s->program->analysis_depth;
    return exits;
}
