#include "check.h"
#include "links.h"
#include "arguments.h"
#include "query.h"
#include "trial_check.h"
#include "sim_actions.h"
#include "quantity.h"
#include "context.h"
#include "context_db.h"
#include "usage.h"
#include "copy_snapshot.h"
#include "text_reverse.h"
#include <string.h>

static Type aggregate_context(Check *s, Function *f, Node *arg, int first, int at, int position) {
    Type variable = f->scheme->parameters[at].variable;
    unsigned id = variable_index(variable);
    for (Node *other = arg->next; other; other = other->next, ++position) {
        Node *expr = other->a;
        if (expr->kind == SPREAD) break;
        if (expr->kind != IDENT && expr->kind != CAST) continue;
        int j = parameter_index(f, other->name, other->token, first, position);
        if (f->params[j].rest) continue;
        Type peer = f->scheme->parameters[j].variable;
        if (!peer || variable_index(peer) != id) continue;
        Type type;
        if (expr->kind == CAST) type = concrete_type(s, expr->token, expr->type);
        else {
            Variable *v = lookup(s, expr->token, false);
            if (!v) continue;
            type = v->ref.type;
        }
        if (list_depth(peer) > list_depth(type)) continue;
        Type hints[MAX_ARGS] = {0};
        hints[id] = match_parameter(peer, type);
        return argument_context(f, at, hints, arg->a);
    }
    return UNKNOWN;
}

typedef struct BorrowedArgument {
    Receivers *owners;
    Token *site;
    struct BorrowedArgument *next;
} BorrowedArgument;

static void borrow(BorrowedArgument **head, Receivers *owners, Token *site) {
    if (!owners) return;
    BorrowedArgument *arg = allocate(sizeof(BorrowedArgument));
    *arg = (BorrowedArgument){owners, site, *head};
    *head = arg;
}

static Type open_view_parameter(Check *s, Function *f, int index, Node *source, Type *bindings) {
    Type pattern = f->scheme->parameters[index].application;
    Record *view = pattern && open_type(pattern) ? record(list_leaf(pattern)) : NULL;
    if (!view || !view->view_of) return UNKNOWN;
    Type actual = UNKNOWN;
    if (source->kind == IDENT) {
        Variable *v = lookup(s, source->token, false);
        if (v && record(list_leaf(v->ref.type)) && record(list_leaf(v->ref.type))->view_of) actual = v->ref.type;
        else if (v) error(source->token, "expected %s, got %s", type_string(pattern), type_string(v->ref.type));
    } else if (source->kind == INDEX) {
        Variable *list = named_view_list(s, source->a);
        if (list) actual = element(list->ref.type);
    }
    if (actual) check_argument(s, f, index, actual, bindings, source->token);
    Type concrete = instantiate_type(source->token, pattern, (TypeBindings){f->scheme, bindings});
    if (!concrete || open_type(concrete))
        error(source->token, "cannot infer the generic types of %s from this argument, pass a binding with a "
                             "declared function type", type_string(pattern));
    return concrete;
}

Receivers *captured_views(Check *s, Node *source, Ref v) {
    Record *r = record(v.type);
    if (!r || !r->view_capture) return NULL;
    if (source->kind == LAMBDA) return v.slot == s->capture_slot ? s->capture_owners : NULL;
    if (source->kind != IDENT) return NULL;
    Variable *named = lookup(s, source->token, false);
    return named ? view_owners(s, named) : NULL;
}

static void retain_receivers(Check *s, BorrowedArgument *head, bool after) {
    for (BorrowedArgument *b = head; b; b = b->next) {
        for (int j = 0; j < b->owners->count; ++j) {
            Ref owner = b->owners->items[j];
            if (after) emit(s, b->site, KEEP_ALIVE, 0, owner.slot, 0, owner.type);
            else emit(s, b->site, READ_BINDING, 0, owner.slot, 0, 0);
        }
    }
}

static void bound_arguments(Node *n, Function *bound) {
    int count = 0;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name || arg->a->kind == SPREAD)
            error(arg->token, "a call through %s takes positional arguments", bound->name->text);
        ++count;
    }
    if (count != bound->count)
        error(n->token, "a call through %s takes %d argument%s, got %d", bound->name->text, bound->count,
              bound->count == 1 ? "" : "s", count);
}

static bool direct_receiver(Check *s, Node *n, Function *f) {
    if (s->tuple_targets || f->contracts || f->member || f->rest || f->keywords || n->kind != METHOD)
        return false;
    int count = 1;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name || (arg->a->kind != IDENT && !literal(arg->a))) return false;
        ++count;
    }
    return count == f->count;
}

bool owned_state(Record *r, int j) {
    Function *f = r->callable;
    return f && f->moves_captures && f->params[f->count - f->captures + j].reference &&
           !pointer_type(r->fields[j].type);
}

Type capture_argument_type(Record *r, int j) {
    Type type = r->fields[j].type;
    return owned_state(r, j) ? borrow_pointer_type(type, 0, false, false) : type;
}

static Ref owned_capture(Check *s, Node *n, Token *field) {
    Node *callee = n->kind == CALL ? n->a : NULL;
    if (s->virtual_self)
        unsupported(n->token, "a function type for a move closure that changes what it captured, call it by name");
    if (!callee || callee->kind != IDENT)
        unsupported(n->token, "calling a move closure that changes what it captured other than through its name");
    Variable *v = lookup(s, callee->token, false);
    if (!v || v->immutable)
        error(callee->token, "calling '%s' changes the values its move closure owns, so it needs a mut binding",
              callee->token->text);
    Node *path = allocate(sizeof(Node));
    *path = (Node){.kind = FIELD, .token = field, .a = callee, .name = field};
    Node *address = allocate(sizeof(Node));
    *address = (Node){.kind = ADDRESS_OF, .token = callee->token, .a = path};
    return value(s, address, UNKNOWN);
}

Ref invoke_bound(Check *s, Node *n, Function *f, Ref receiver, const Ref *first, Node *thread) {
    if (f->receiver && f->receiver->helpers && instance_method(f))
        error(n->token, "a method of the handler '%s' is called only from its arms and its other methods",
              f->receiver->name->text);
    Record *value = s->callee_value;
    Ref callee = s->callee_ref;
    Function *bound = s->callee_bound;
    s->callee_value = NULL;
    s->callee_ref = (Ref){0};
    s->callee_bound = NULL;
    if (bound) bound_arguments(n, bound);
    Ref actual = receiver;
    Instruction *address = s->instance->last;
    Function *original = f;
    if (s->context && !value) f = context_function(s, f);
    if (trial_generator(f)) {
        Function *caller = s->instance->function;
        if (thread || (!caller->test && !trial_generator(caller)))
            error(n->token, "property generator '%s' requires a test or generator", f->name->text);
        if (s->handler || s->handled) error(n->token, "generator choices cannot be intercepted by a handler");
        if (caller->test && (!caller->trial || !caller->trial->draws))
            error(n->token, "draw a property before using a generator");
    }
    Type *types = allocate(sizeof(Type) * (size_t)f->count);
    Ref *args = allocate(sizeof(Ref) * (size_t)f->count);
    bool named_outputs = named_result(f) != NULL;
    bool pointers = s->instance->function->addresses || s->instance->pointers;
    bool track = named_outputs || pointers || (receiver.type && !f->member && f->count > 1);
    uint16_t *origins = f->count && track ? allocate((size_t)f->count * sizeof(uint16_t)) : NULL;
    BorrowedArgument *borrowed = NULL;
    Type *bindings = f->scheme && f->scheme->count ? allocate(f->scheme->count * sizeof(Type)) : NULL;
    bool constructing = is_constructor(f) && generic_record(f->receiver);
    if (constructing && n->type) {
        Record *target = record(n->type);
        if (!target || record_model(target) != f->receiver || target->application->open)
            error(n->token, "invalid constructor type");
        memcpy(bindings, target->application->arguments, f->scheme->count * sizeof(Type));
    }
    Node **pending = NULL;
    Token **waiting = NULL;
    Record *view = record(receiver.type);
    int pos = 0;
    if (receiver.type) {
        if (s->instance->scalar_locals) check_scalar_argument(s, n->token, receiver, true);
        if (generic_record(f->receiver))
            check_argument(s, f, 0, receiver.type, bindings, n->token);
        else if (!view->view_of)
            receiver = convert(s, n->token, receiver, f->receiver->type | (receiver.type & TAINT), false);
        else if (s->loans) {
            Node *root = n->a->kind == INDEX ? n->a->a : n->a;
            borrow(&borrowed, view_owners(s, lookup(s, root->token, false)), root->token);
        }
        if ((named_outputs || pointers) && !view->view_of && large_value(receiver.type)) origins[0] = receiver.slot;
        bool direct = !first && !linear(receiver.type) && direct_receiver(s, n, f);
        args[0] = view->view_of || direct ? receiver : snapshot(s, n->token, receiver, false);
        types[0] = receiver.type;
        pos = 1;
    }
    if (first && !n->b) {
        for (int index = pos; index < f->count; ++index) {
            Type target = member_parameter(f, receiver.type, index);
            Ref v = convert(s, n->token, first[index - pos], target, false);
            if (s->instance->scalar_locals && !f->params[index].copy) check_scalar_argument(s, n->token, v, false);
            if (f->scheme) check_argument(s, f, index, v.type, bindings, n->token);
            if (origins && !f->params[index].copy && large_value(v.type)) origins[index] = v.slot;
            args[index] = v;
            types[index] = v.type;
        }
    }
    Arguments arguments = {.next = n->b};
    Extras rest[2] = {0};
    Token **provided = NULL;
    const Param *typed = f->rest && f->params[f->rest - 1].rest == TYPED_REST ? f->params + f->rest - 1 : NULL;
    while (next_argument(s, &arguments, pos >= f->rest - 1 ? typed : NULL)) {
        Node *arg = arguments.arg;
        if (arg->mode) error(arg->token, "split annotation requires the built-in sum");
        int index = parameter_index(f, arguments.name, arg->token, receiver.type != UNKNOWN, pos++);
        unsigned kind = f->params[index].rest;
        if (arguments.list && kind != TYPED_REST)
            error(arg->token, "a list or slice can spread only into a typed rest parameter");
        if (kind) {
            collect_extra(s, f, &arguments, &rest[kind == KEYWORD_REST], index, bindings);
            continue;
        }
        if (types[index] || (pending && pending[index]))
            error(arg->token, "parameter '%s' supplied twice", f->params[index].name->text);
        if (origins) origins[index] = 0;
        if (f->params[index].atomic) {
            if (arguments.value.type || (first && arg == n->b))
                error(arg->token, "expected an atomic address");
            args[index] = atomic_argument(s, arg->a, f->params[index].atomic);
            types[index] = ATOMIC_REF;
            continue;
        }
        if (arguments.value.type && arguments.name) {
            if (!provided) provided = allocate((size_t)f->count * sizeof(*provided));
            provided[index] = arg->token;
            Ref field = arguments.value;
            if (s->instance->scalar_locals && !f->params[index].copy) check_scalar_argument(s, arg->token, field, false);
            if (origins && !f->params[index].copy && large_value(field.type)) origins[index] = field.slot;
            if (owned_type(field.type) || record(field.type)) field = snapshot(s, arg->token, field, false);
            args[index] = field;
            continue;
        }
        if (provided) provided[index] = NULL;
        Type expected = bound && !actual.type ? bound->params[index].type : f->params[index].type;
        if (bound && !actual.type && open_type(expected)) expected = instantiate_type(arg->token, expected, s->bindings);
        Type variable = bindings ? f->scheme->parameters[index].variable : UNKNOWN;
        if (bindings && f->scheme->parameters[index].application && !arguments.value.type &&
            (arg->a->kind == CALL || arg->a->kind == ARRAY || arg->a->kind == TUPLE ||
             arg->a->kind == TABLE_LITERAL))
            expected = argument_context(f, index, bindings, arg->a);
        if (!expected && bindings && !arguments.value.type && empty_table(arg->a) &&
            (variable || f->scheme->parameters[index].application)) {
            if (!pending) pending = allocate((size_t)f->count * sizeof(Node *));
            pending[index] = arg;
            continue;
        }
        if (variable && !arguments.value.type && !(first && arg == n->b)) {
            expected = argument_context(f, index, bindings, arg->a);
            if (!expected && f->scheme->formals[variable_index(variable)].shared) {
                if ((literal(arg->a) && !is(arg->a->token, "none")) ||
                    (arg->a->kind == ARRAY && !arg->a->a)) {
                    if (!pending) pending = allocate((size_t)f->count * sizeof(Node *));
                    pending[index] = arg;
                    continue;
                }
                if (arg->a->kind == ARRAY || arg->a->kind == TUPLE)
                    expected = aggregate_context(s, f, arg, receiver.type != UNKNOWN, index, pos);
            }
        }
        Type view_param = f->params[index].type;
        if (bindings && !view_param && !arguments.value.type && !(first && arg == n->b))
            view_param = open_view_parameter(s, f, index, arg->a, bindings);
        Record *r = record(list_leaf(view_param));
        Type function_view = r && r->view_of ? UNKNOWN : callable_view_source(s, arg->a);
        Ref v;
        if (arguments.value.type) v = convert(s, arg->token, arguments.value, expected, false);
        else if (first && arg == n->b) v = convert(s, arg->token, *first, f->params[index].type, false);
        else if ((r && r->view_of) || function_view) {
            Receivers *owners = NULL;
            v = view_argument(s, arg->a, function_view ? function_view : view_param, &owners);
            borrow(&borrowed, owners, arg->a->token);
        } else {
            v = parameter_value(s, arg->a, expected, f->params[index].shape);
            if (s->loans) borrow(&borrowed, captured_views(s, arg->a, v), arg->a->token);
        }
        if (bound) {
            v = convert(s, arg->token, v, expected, false);
            if (f->params[index].type) v = convert(s, arg->token, v, f->params[index].type, false);
        }
        if (s->instance->scalar_locals && !f->params[index].copy) check_scalar_argument(s, arg->token, v, false);
        if (f->scheme && callable_waits(f, index, v.type, bindings)) {
            if (!waiting) waiting = allocate((size_t)f->count * sizeof(Token *));
            waiting[index] = arg->token;
        } else if (f->scheme) check_argument(s, f, index, v.type, bindings, arg->token);
        if (origins && !f->params[index].copy && large_value(v.type)) origins[index] = v.slot;
        Record *object = record(v.type);
        if ((owned_type(v.type) && !literal(arg->a) && arg->a->kind != ARRAY) ||
            (object && !object->view_of && !linear(v.type)))
            v = snapshot(s, arg->token, v, false);
        args[index] = v;
        types[index] = v.type;
    }
    if (provided) {
        for (int j = 0; j < f->count; ++j) {
            Token *site = provided[j];
            if (!site) continue;
            args[j] = convert(s, site, args[j], f->params[j].type, false);
            if (f->scheme) check_argument(s, f, j, args[j].type, bindings, site);
            types[j] = args[j].type;
        }
    }
    for (int j = 0; value && j < value->count; ++j) {
        int index = f->count - f->captures + j;
        if (owned_state(value, j)) {
            args[index] = owned_capture(s, n, value->fields[j].name);
            types[index] = args[index].type;
            continue;
        }
        args[index] = field_ref(callee, value->fields[j]);
        if (pointer_type(args[index].type)) args[index] = pointer_value(s, args[index]);
        types[index] = value->fields[j].type;
    }
    if (pending || rest[0].pending) literal_arguments(s, f, pending, rest, bindings, args, types);
    for (int j = 0; waiting && j < f->count; ++j)
        if (waiting[j]) check_argument(s, f, j, types[j], bindings, waiting[j]);
    if (f->rest || f->keywords) {
        for (int k = 0; k < 2; ++k) {
            int index = (k ? f->keywords : f->rest) - 1;
            if (index < 0) continue;
            args[index] = finish_arguments(s, f, n->token, rest + k, index, bindings);
            types[index] = args[index].type;
        }
    }
    Variable *scope = s->vars;
    ReceiverRange range = s->receivers;
    s->receivers.expression = NULL;
    Module *module = s->module;
    TypeBindings caller_types = s->bindings;
    s->module = original->module;
    s->vars = NULL;
    s->bindings = (TypeBindings){f->scheme, bindings};
    for (int i = f->count - f->captures; i < f->count; ++i) {
        Variable *capture = declare_argument(s, f->params[i].name, args[i]);
        capture->capture = true;
    }
    int total = 0, last_default = -1;
    bool pointer_args = false;
    for (int i = 0; i < f->count; ++i)
        if (!types[i]) last_default = i;
    for (int i = 0; i < f->count; ++i) {
        Param param = f->params[i];
        if (!types[i]) {
            if (!param.value) error(n->token, "missing argument '%s'", param.name->text);
            Type expected = bindings ? argument_context(f, i, bindings, param.value) : param.type;
            Ref v = parameter_value(s, param.value, expected, param.shape);
            if (linear(v.type)) error(param.name, "a linear parameter cannot have a default");
            if (f->scheme) check_argument(s, f, i, v.type, bindings, param.name);
            args[i] = v;
            types[i] = v.type;
        }
        if (bindings && pointer_type(f->scheme->parameters[i].application)) {
            Type expected = concrete_type(s, param.name, f->scheme->parameters[i].application);
            args[i] = convert(s, n->token, args[i], expected, false);
            types[i] = args[i].type;
        }
        if (record(types[i]) && record(types[i])->scoped_worker)
            error(n->token, "a thread borrowing a stack atomic must be joined by its owner");
        if (record(types[i]) && record(types[i])->task)
            error(n->token, "a task must be awaited by its owner");
        if (param.shape) require_shape(s, n->token, param, args + i, bindings);
        else args[i].shape = 0;
        pointer_args |= pointer_type(types[i]) || borrowed_record(types[i]);
        if (param.copy && copy_argument_snapshot(plain_target(types[i]) || pointer_type(types[i]) ||
                                                quantity(types[i]), args[i].shape, i, last_default))
            args[i] = snapshot(s, n->token, args[i], true);
        if (param.text_access && view && view->view_of)
            require_text_access(s, n->token, args[i], param.text_access);
        if (string(param.type) && !text_view_type(param.type) && text_view_type(args[i].type)) {
            if (param.text_access && !param.copy) error(n->token, "string views are immutable; use copy(view)");
            args[i].type = types[i] = param.type;
        }
        if (!param.captured) {
            Variable *argument = declare_argument(s, param.name, args[i]);
            argument->atomic = param.atomic;
            argument->keywords = param.rest == KEYWORD_REST;
        }
        total += value_slots(types[i]);
    }
    if (s->tuple_targets) tuple_addresses(s, n, scope, module, caller_types);
    if (constructing) {
        for (unsigned j = 0; j < f->scheme->count; ++j)
            if (!bindings[j]) error(n->token, "cannot infer type argument '%s' for %s",
                                    f->scheme->formals[j].name->text, f->name->text);
    }
    if (f->contracts && instance_method(f)) bind_fields(s, f);
    check_preconditions(s, f, n->token);
    if (n->kind == PROPERTY && is_constructor(f)) trial_preconditions(s, n, f);
    s->module = module;
    s->vars = scope;
    s->receivers = range;
    s->bindings = caller_types;
    int base = total ? slots(s, n->token, total) : 0;
    int at = base;
    uint16_t *inputs = NULL;
    if (value && linear(callee.type)) move_resource(s, n->token, callee);
    for (int j = 0; j < f->count; ++j) {
        if ((!receiver.type || j) && !(value && j >= f->count - f->captures)) move_resource(s, n->token, args[j]);
        emit(s, n->token, COPY, at, args[j].slot, 0, types[j]);
        int width = value_slots(types[j]);
        uint16_t *fields = f->params[j].rest ? rest[f->params[j].rest == KEYWORD_REST].origins : NULL;
        if (fields || (origins && origins[j])) {
            if (!inputs) inputs = allocate((size_t)(total + 1) * sizeof(uint16_t));
            for (int k = 0; k < width; ++k) inputs[at - base + k + 1] = fields ? fields[k] : origins[j] + k;
        }
        at += width;
    }
    if (borrowed) retain_receivers(s, borrowed, false);
    Dispatch *virtual_call = NULL;
    Record *base_view = view ? view->view_of : NULL;
    if (s->becoming == n && f == s->instance->function && !s->instance->result)
        s->instance->result = NEVER;
    Instance *instance;
    Context *caller_context = s->context;
    if (value) s->context = value->callable_context;
    if (base_view && base_view->interface)
        instance = interface_call(s, base_view, f, types, &virtual_call);
    else instance = cpu_callee(s, f, types, &virtual_call, bindings,
                               pointer_args ? borrow_layout(s, f, args, total) : NULL);
    s->context = caller_context;
    if (base_view && !base_view->interface) {
        if (virtual_call) error(f->name, "a dynamic method cannot also select a target at startup");
        virtual_call = dispatch(s, f, view, types);
    }
    if (s->program->contexts) {
        if (!virtual_call) remember_call(s, original, instance);
        else if (base_view && base_view->interface) remember_view_call(s, virtual_call);
        else for (size_t j = 0; j < virtual_call->count; ++j)
            remember_call(s, virtual_call->base ? virtual_call->targets[j]->function : original, virtual_call->targets[j]);
    }
    struct Pointer *returned = NULL;
    if (pointer_args || pointer_type(instance->result) || borrowed_record(instance->result))
        returned = pointer_call(s, n, instance, args, origins, thread || virtual_call || s->becoming == n);
    if (thread) {
        if (typed_outcome_return(instance)) {
            s->program->has_native_task_outcomes = true;
        }
        if (virtual_call || borrowed) error(n->token, "worker requires a concrete entry without borrowed views");
        if (thread->kind == SPAWN) return begin_task(s, n->token, instance, base, args);
        return begin_thread(s, n->token, instance, base, thread->next, args, rest[0].stack);
    }
    Type transfer = transfer_type(instance);
    int dst = slots(s, n->token, value_slots(transfer));
    Instruction *i = emit(s, n->token, INVOKE, dst, base, 0, transfer);
    if (rest[0].stack) rest[0].stack->call = i;
    i->callee = instance;
    i->dispatch = virtual_call;
    i->writes_receiver = instance->receiver_result != 0;
    if (inputs && named_outputs) {
        s->tuple_call = i;
        s->tuple_inputs = inputs;
    }
    fallible(s, i, 0);
    for (int j = 0; j < f->count; ++j) {
        if (pointer_type(types[j]) || borrowed_record(types[j])) keep_pointer(s, n->token, args[j]);
        if (!string(types[j])) continue;
        if (!i->actual_access) i->actual_access = allocate((size_t)f->count);
        i->actual_access[j] = args[j].access;
    }
    if (i->writes_receiver) {
        update_receiver(s, n, actual, address, i, inputs);
        if (borrowed) retain_receivers(s, borrowed, false);
    }
    if (borrowed) retain_receivers(s, borrowed, true);
    Ref result = reference(dst, instance->result);
    if (pointer_type(result.type)) result.pointer = returned;
    else if (borrowed_record(result.type)) returned_fields(s, n->token, result, returned);
    result.access = f->result_access;
    if (string(result.type) || type_contains_text_views(result.type)) {
        bool result_view = instance->result_text_view || result.text_view;
        bool aggregate_views = !string(result.type) && type_contains_text_views(result.type);
        for (int j = 0; j < f->count && j < 64; ++j) {
            if (!(instance->text_result_aliases & (UINT64_C(1) << j))) continue;
            result_view |= args[j].text_view;
        }
        if (result_view) {
            result.type = immutable_text_type(result.type);
            result.text_view = true;
            result.access = TEXT_READ;
        }
        if (aggregate_views) result.contains_views = true;
        for (int j = 0; j < f->count && j < 64; ++j) {
            if (!(instance->text_result_aliases & (UINT64_C(1) << j))) continue;
            Ref origin = args[j];
            if (result_view || aggregate_views) {
                if (string(origin.type) && !origin.text_view)
                    origin = immutable_text_view(s, reference(origin.slot, origin.type), origin);
                inherit_text_view_origins(&result, origin);
            } else if (!result.text_owner) result.text_owner = origin.text_owner;
        }
    }
    return result;
}

static Ref invoke(Check *s, Node *n, Function *f, Ref receiver) {
    return invoke_bound(s, n, f, receiver, NULL, NULL);
}

Ref construct(Check *s, Node *n, Record *r) {
    if (pure_clause(s))
        error(n->token, "contract requires a pure expression");
    if (!r->constructor) {
        Ref result = aggregate(s, n, r);
        if (s->program->querying && !r->tuple && r->name) {
            Token *name = n->kind == METHOD ? n->name : n->a->token;
            if (is(name, r->name->text)) query_reference(s->program, s->instance, name, r->name, result.type);
        }
        return result;
    }
    Function *f = r->constructor;
    if (private_name(f->name) && s->module != f->module)
        error(n->token, "private constructor for %s", r->name->text);
    if (r->application && !r->application->open) {
        Node call_node = *n;
        call_node.type = r->type;
        return invoke(s, &call_node, f, (Ref){0});
    }
    return invoke(s, n, f, (Ref){0});
}

Ref initialize_base(Check *s, Token *site, Record *base) {
    Node call_node = {.token = site};
    return invoke(s, &call_node, base->constructor, (Ref){0});
}

Ref invoke_values(Check *s, Node *n, Function *f, Ref receiver, const Ref *values) {
    if (pure_clause(s))
        error(n->token, "contract requires a pure expression");
    Node call_node = {.token = n->token, .a = n->a};
    return invoke_bound(s, &call_node, f, receiver, values, NULL);
}

Ref perform_call(Check *s, Node *n, Type expected) {
    if (pure_clause(s)) error(n->name, "a contract cannot perform an operation");
    bool started = s->resumable && s->instance->function->resumable->started;
    if (s->yielding && is(n->name, "Yield")) return yield_to_loop(s, n);
    if (s->resumable && !started && is(n->name, "Yield")) return resumable_yield(s, n);
    Function *keep = s->program->continuation ? keeping_arm(s, n->name) : NULL;
    if (keep) {
        if (!started || s->inlined)
            unsupported(n->name, "an operation whose arm keeps its continuation, performed outside a function run by start");
        return continuation_pause(s, n, keep, expected);
    }
    Ref args[MAX_ARGS];
    int count = 0;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name || arg->a->kind == SPREAD) unsupported(arg->token, "named or spread operation arguments");
        if (count == MAX_ARGS) error(arg->token, "too many operation arguments");
        args[count] = value(s, arg->a, UNKNOWN);
        ++count;
    }
    HandlerExit saved;
    Function *arm = perform_arm(s, n, &saved);
    if (count != arm->count)
        error(n->name, "'%s' takes %d argument%s here", n->name->text, arm->count, arm->count == 1 ? "" : "s");
    if (!arm->abortive) {
        Ref result = invoke_values(s, n, arm, (Ref){0}, args);
        leave_handler_arm(s, saved);
        return result;
    }
    Binding *b = saved.binding;
    bool paused = s->resumable && b->abort && b->abort_instance != s->instance;
    if (!paused && (!b->abort || b->abort_instance != s->instance))
        unsupported(n->name, "an operation whose handler arm may not resume, performed outside the apply block's own body");
    Token *t = n->name;
    if (arm->drops) {
        invoke_values(s, n, arm, (Ref){0}, args);
        leave_handler_arm(s, saved);
        if (paused) {
            resumable_abort(s, t, b, n->name);
            return reference(0, NEVER);
        }
        for (Variable *v = s->vars; v && v != b->abort_vars; v = v->next)
            if (linear(v->ref.type)) emit(s, t, END_BINDING, v->ref.slot, 0, 0, 0);
        leave_guards(s, t, b->abort_guards);
        jump(s, t, JUMP, 0, b->abort);
        return reference(0, NEVER);
    }
    Label *handler = s->handler, *dropped = label(), *resumed = label(), *absent = label();
    dropped->failure_relay = handler;
    unsigned handled = s->handled;
    s->handler = dropped;
    s->handled |= ABSENT_MASK;
    Ref result = invoke_values(s, n, arm, (Ref){0}, args);
    s->handler = handler;
    s->handled = handled;
    leave_handler_arm(s, saved);
    Ref kept = result;
    if (result.type && result.type != VOID && result.type != NEVER) {
        kept = reference(slots(s, t, value_slots(result.type)), result.type);
        emit(s, t, COPY, kept.slot, result.slot, 0, result.type);
    }
    jump(s, t, JUMP, 0, resumed);
    bind_label(s, dropped);
    jump(s, t, IF_TAG, NONE, absent);
    jump(s, t, PROPAGATE, 0, handler);
    bind_label(s, absent);
    emit(s, t, CATCH, 0, 0, 0, 0);
    if (paused) resumable_abort(s, t, b, n->name);
    else {
        for (Variable *v = s->vars; v && v != b->abort_vars; v = v->next)
            if (linear(v->ref.type)) emit(s, t, END_BINDING, v->ref.slot, 0, 0, 0);
        leave_guards(s, t, b->abort_guards);
        jump(s, t, JUMP, 0, b->abort);
    }
    bind_label(s, resumed);
    return kept;
}

static Token *hidden_token(Token *site, const char *text) {
    Token *name = allocate(sizeof(Token));
    *name = *site;
    name->kind = NAME;
    name->text = (char *)text;
    name->length = (uint32_t)strlen(text);
    return name;
}

Ref table_items(Check *s, Node *n, Ref source) {
    Token *site = n->name;
    Token *key = hidden_token(site, "item key"), *item = hidden_token(site, "item value");
    Variable *scope = s->vars;
    if (source.type) {
        Token *name = hidden_token(site, "item source");
        declare(s, name, source, true);
        Node *receiver = allocate(2 * sizeof(Node));
        receiver[0] = (Node){.kind = IDENT, .token = name};
        receiver[1] = *n;
        receiver[1].a = receiver;
        n = receiver + 1;
    }
    Node *nodes = allocate(6 * sizeof(Node));
    Node *read_key = nodes, *read_item = nodes + 1, *first = nodes + 2, *second = nodes + 3;
    Node *pair = nodes + 4, *list = nodes + 5;
    *read_key = (Node){.kind = IDENT, .token = key};
    *read_item = (Node){.kind = IDENT, .token = item};
    *second = (Node){.kind = ARGUMENT, .token = site, .a = read_item};
    *first = (Node){.kind = ARGUMENT, .token = site, .a = read_key, .next = second};
    *pair = (Node){.kind = TUPLE, .token = site, .a = first};
    Node *names = allocate(sizeof(Node));
    *names = (Node){.kind = IDENT, .token = item};
    *list = (Node){.kind = COMPREHENSION, .token = site, .mode = BUILD_LIST, .a = pair, .b = n, .name = key, .d = names};
    Ref result = value(s, list, UNKNOWN);
    leave(s, scope);
    return result;
}

static void print_value(Check *s, Token *t, int display, Ref v) {
    if ((record(list_leaf(v.type)) && record(list_leaf(v.type))->callable) || callable_view_rule(list_leaf(v.type)))
        error(t, "cannot print a function value");
    if (pointer_type(v.type)) error(t, "cannot print a safe pointer, dereference it first");
    if (generator_of(v.type)) error(t, "cannot print a generator, loop over it instead");
    v = refined_value(v);
    Quantity *q = quantity(v.type);
    if (q) {
        if (display) print_value(s, t, display, quantity_format(s, t, v));
        else {
            const char *symbol = unit_name(q->unit);
            output_part(s, t, quantity_scalar(v), false);
            output_part(s, t, text_value(s, t, ASCII, (char *)symbol, strlen(symbol)), false);
        }
        return;
    }
    bool nested = nested_rows(v.type);
    if (row_record(v.type) || nested) {
        print_value(s, t, display, text_value(s, t, STR, "[", 1));
        int length = slots(s, t, 1);
        emit(s, t, LENGTH, length, v.slot, 0, 0);
        int index = constant(s, t, I64, 0).slot;
        Label *done = label(), *loop = label();
        jump(s, t, IF_FALSE, length, done);
        bind_label(s, loop);
        if (nested) {
            int item = slots(s, t, 1);
            emit(s, t, GET, item, v.slot, index, list_info(v.type));
            print_value(s, t, display, reference(item, element(v.type)));
        } else print_value(s, t, display, row_get(s, t, v, index, 0, false));
        int one = constant(s, t, I64, 1).slot;
        emit(s, t, MATH, index, index, one, I64 | (ADD << 8));
        emit(s, t, IF_COMPARE, 0, index, length, I64 | (GE << 8))->target = done;
        print_value(s, t, display, text_value(s, t, STR, ", ", 2));
        jump(s, t, JUMP, 0, loop);
        bind_label(s, done);
        print_value(s, t, display, text_value(s, t, STR, "]", 1));
        return;
    }
    Record *r = record(v.type);
    if (r && r->capability) error(t, "cannot print an opaque capability");
    if (display && r && r->view_of) error(t, "cannot display a dynamic view");
    if (!r) {
        if (display) {
            Type leaf = list_leaf(v.type);
            if (!integer(leaf) && !floating(leaf) && !string(leaf) && unqualified(leaf) != BOOL)
                error(t, "notebook.show requires a plain value");
            fallible(s, emit(s, t, DISPLAY, display, v.slot, display, v.type), ERROR);
        } else output_part(s, t, v, false);
        return;
    }
    if (r->tag_type) {
        Label *done = label();
        for (int j = 0; j < r->count; ++j) {
            if (r->module != s->module && (private_name(r->name) || private_name(r->fields[j].name)))
                error(t, "cannot print a private variant");
            Label *next = label();
            jump(s, t, IF_FALSE, variant_test(s, t, v, j).slot, next);
            print_value(s, t, display, variant_payload(s, t, v, j));
            jump(s, t, JUMP, 0, done);
            bind_label(s, next);
        }
        bind_label(s, done);
        return;
    }
    if (!r->tuple) print_value(s, t, display, text_value(s, t, STR, r->name->text, r->name->length));
    print_value(s, t, display, text_value(s, t, STR, "(", 1));
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        if (j) print_value(s, t, display, text_value(s, t, STR, ", ", 2));
        if (f.name && !vector_type(v.type)) {
            if (!r->tuple && f.scope != s->module && private_name(f.name))
                error(t, "cannot print a private field");
            print_value(s, t, display, text_value(s, t, STR, f.name->text, f.name->length));
            print_value(s, t, display, text_value(s, t, STR, "=", 1));
        }
        print_value(s, t, display, reference(v.slot + f.offset, f.type));
    }
    if (r->tuple && r->count == 1) print_value(s, t, display, text_value(s, t, STR, ",", 1));
    print_value(s, t, display, text_value(s, t, STR, ")", 1));
}

static Ref display_call(Check *s, Node *n) {
    if (!n->b || n->b->next || n->b->name || n->b->mode)
        error(n->token, "notebook.show expects one positional argument");
    if (s->contract) error(n->token, "notebook.show is not a pure expression");
    Binding *io = context_binding(s, IO_SLOT);
    if (io && io->source) error(n->token, "notebook.show cannot bypass an I/O provider");
    Ref v = temporary_value(s, n->b->a, UNKNOWN);
    if (linear(v.type)) error(n->token, "cannot display a linear value");
    if (s->context) charge_work(s, n->token);
    int budget = constant(s, n->token, U64, 0).slot;
    print_value(s, n->token, budget, v);
    fallible(s, emit(s, n->token, DISPLAY, budget, 0, budget, VOID), ERROR);
    return reference(0, VOID);
}

static Ref random_value(Check *s, Node *n) {
    if (n->b) error(n->token, "rand takes no arguments");
    Binding *b = context_binding(s, RANDOM_SLOT);
    if (b) {
        if (b->provider == s->instance->function)
            error(n->token, "rand provider calls its own slot");
        Ref x = invoke(s, n, b->provider, (Ref){0});
        if (x.type != I32) error(b->slot, "rand provider must return int");
        return x;
    }
    if (s->context) charge_work(s, n->token);
    if (simulation_active(s)) return simulation_random(s, n);
    int dst = slots(s, n->token, 1);
    Instruction *op = emit(s, n->token, RANDOM_VALUE, dst, 0, 0, 0);
    op->reasons = 1u << E_RANDOM;
    fallible(s, op, ERROR);
    return reference(dst, I32);
}

static Ref print_call(Check *s, Node *n) {
    Binding *b = context_binding(s, IO_SLOT);
    if (b && b->source) {
        Token *name = n->kind == METHOD ? n->name : n->a->token;
        Function *f = resolve_public(b->source, name);
        if (!f) error(b->slot, "io provider requires print");
        if (f == s->instance->function) error(n->token, "io provider calls its own slot");
        Ref result = invoke(s, n, f, (Ref){0});
        if (result.type != VOID) error(b->slot, "io print must return void");
        return result;
    }
    Ref values[MAX_ARGS], separator = {0}, end = {0};
    int count = 0;
    unsigned spread = 0;
    Arguments args = {.next = n->b};
    while (next_argument(s, &args, NULL)) {
        Node *arg = args.arg;
        if (args.list) error(arg->token, "a list or slice can spread only into a typed rest parameter");
        if (args.name) {
            Ref *option = is(args.name, "sep") ? &separator : is(args.name, "end") ? &end : NULL;
            if (!option) error(arg->token, "unknown print option, use sep or end");
            unsigned bit = option == &separator ? 1 : 2;
            if (option->type && !(spread & bit)) error(arg->token, "duplicate print option");
            if (args.value.type) spread |= bit;
            else spread &= ~bit;
            *option = args.value.type ? convert(s, arg->token, args.value, STR, false) : temporary_value(s, arg->a, STR);
        } else {
            if (count == MAX_ARGS) error(arg->token, "too many arguments after spreading");
            Ref v = args.value.type ? args.value : temporary_value(s, arg->a, UNKNOWN);
            if (record(v.type) && record(v.type)->capability) error(arg->token, "cannot print an opaque capability");
            if (linear(v.type)) error(arg->token, "print a field instead of a linear value");
            if ((v.type & LIST) || table_type(v.type) || record(v.type)) v = snapshot(s, arg->token, v, false);
            values[count++] = v;
        }
    }
    if (!separator.type && count > 1) separator = text_value(s, n->token, STR, " ", 1);
    if (!end.type) end = text_value(s, n->token, STR, "\n", 1);
    if (s->context) charge_work(s, n->token);
    for (int i = 0; i < count; ++i) {
        if (i) output_part(s, n->token, separator, false);
        print_value(s, n->token, 0, values[i]);
    }
    output_part(s, n->token, end, true);
    return reference(0, VOID);
}

static Ref single_argument(Check *s, Node *n, Type expected) {
    Arguments args = {.next = n->b};
    if (!next_argument(s, &args, NULL) || args.name) error(n->token, "expected one positional argument");
    if (args.list) error(args.arg->token, "a list or slice can spread only into a typed rest parameter");
    Ref v = args.value.type ? convert(s, args.arg->token, args.value, expected, false) :
            n->kind == CALL && is(n->a->token, "copy") ? variant_source(s, args.expression, expected) :
            value(s, args.expression, expected);
    if (next_argument(s, &args, NULL)) error(n->token, "expected one positional argument");
    return v;
}

static Ref floor_division(Check *s, Token *name, Node *arg) {
    if (arg && arg->next && !arg->next->next && !arg->name && !arg->next->name &&
        arg->a->kind != SPREAD && arg->next->a->kind != SPREAD)
        return arithmetic(s, name, FLOOR_DIV, arg->a, arg->next->a, UNKNOWN);
    Ref values[2] = {0};
    Node *pending[2] = {0};
    int count = 0;
    Arguments args = {.next = arg};
    while (next_argument(s, &args, NULL)) {
        if (args.list) error(args.arg->token, "a list or slice can spread only into a typed rest parameter");
        if (args.name || count == 2) error(name, "floordiv(a, b) requires two positional arguments");
        if (args.value.type) values[count] = args.value;
        else if (literal(args.expression)) pending[count] = args.expression;
        else values[count] = value(s, args.expression, UNKNOWN);
        ++count;
    }
    if (count != 2) error(name, "floordiv(a, b) requires two positional arguments");
    if (pending[0] && pending[1]) return arithmetic(s, name, FLOOR_DIV, pending[0], pending[1], UNKNOWN);
    for (int j = 0; j < 2; ++j) {
        if (!pending[j]) continue;
        values[j] = arithmetic_operand(s, FLOOR_DIV, pending[j], values[1 - j].type, !j, UNKNOWN);
    }
    return math_op(s, name, FLOOR_DIV, values[0], values[1]);
}

static Ref input_call(Check *s, Node *n, Type integer_type) {
    Token *site = n->kind == METHOD ? n->name : n->a->token;
    if (integer_type && pure_clause(s)) error(site, "contract requires a pure expression");
    if (integer_type && s->program->arch != ARCH_AMD64) unsupported(site, "read_int on this target");
    Binding *b = context_binding(s, IO_SLOT);
    Node *stream = n->b;
    if (!stream || stream->name || stream->a->kind != IDENT || !is(stream->a->token, "stdin") ||
        lookup(s, stream->a->token, false))
        error(site, "%s requires stdin and an optional max byte count", site->text);
    for (Import *i = s->module->imports; i; i = i->next)
        if (!i->qualified && i->standard && is(i->standard, "stdio") && is(i->alias, "stdin"))
            use_import(s, i);
    uint64_t max = 1u << 20;
    Ref cap = {0};
    Node *limit = stream->next;
    if (limit) {
        if (limit->next || !limit->name || !is(limit->name, "max"))
            error(limit->token, "expected max byte count");
        cap = value(s, limit->a, I32);
        if (!cap.known || cap.bits > INT32_MAX) error(limit->token, "max must be a nonnegative constant");
        max = cap.bits;
    }
    if (integer_type) {
        if (b && b->source) unsupported(site, "read_int with a custom io provider");
        if (max > 1u << 20) error(site, "read_int max exceeds 1048576 bytes");
        int dst = slots(s, site, 1);
        if (s->context) charge_work(s, site);
        Instruction *op = emit(s, site, INPUT_INT, dst, 0, 0, (max << 8) | integer_type);
        op->reasons = (1u << E_READ) | (1u << E_LONG) | (1u << E_INTEGER) |
                      (1u << E_DENIED) | (1u << E_REVOKED);
        fallible(s, op, NONE | ERROR);
        return reference(dst, integer_type);
    }
    if (b && b->source) {
        Token *name = site;
        Function *f = resolve_public(b->source, name);
        if (!f) error(b->slot, "io provider requires read_line");
        if (f == s->instance->function) error(n->token, "io provider calls its own slot");
        Node call_node = *n;
        call_node.b = limit;
        Ref result = invoke_bound(s, &call_node, f, (Ref){0}, limit ? &cap : NULL, NULL);
        if (!byte_string(result.type)) error(b->slot, "io read_line must return a byte string");
        if (max < INT32_MAX) {
            if (!limit) cap = constant(s, name, I32, max);
            Ref length = reference(slots(s, name, 1), I32);
            emit(s, name, LENGTH, length.slot, result.slot, 0, 0);
            Ref within = compare(s, name, LE, length, cap);
            Label *accepted = label();
            jump(s, name, IF_TRUE, within.slot, accepted);
            Instruction *fail = emit(s, name, FAIL, 0, 0, 0, 0);
            fail->reasons = 1u << E_LONG;
            fallible(s, fail, ERROR);
            bind_label(s, accepted);
        }
        return reference(result.slot, STR | TAINT);
    }
    int dst = slots(s, n->token, 1);
    if (s->context) charge_work(s, n->token);
    Instruction *i = emit(s, n->token, INPUT, dst, 0, 0, max);
    i->reasons = (1u << E_MEMORY) | (1u << E_READ) | (1u << E_LONG);
    fallible(s, i, NONE | ERROR);
    return reference(dst, STR | TAINT);
}

static unsigned reduction_width(Check *s, Token *site, Type type, Node *options) {
    Token *reassociate = NULL;
    unsigned width = 0;
    for (Node *arg = options; arg; arg = arg->next) {
        Node *option = arg->a;
        if (arg->name) error(arg->name, "sum accepts split(n) and reassociate");
        if (option->kind == IDENT && is(option->token, "reassociate")) {
            if (reassociate) error(arg->token, "duplicate reassociate");
            reassociate = arg->token;
            continue;
        }
        Node *factor = NULL;
        if (arg->mode) factor = option;
        else if (option->kind == CALL && option->a->kind == IDENT && is(option->a->token, "split") &&
                 option->b && !option->b->name && !option->b->next) factor = option->b->a;
        if (!factor) error(arg->token, "sum accepts split(n) and reassociate");
        if (width) error(arg->token, "duplicate split directive");
        Ref value_ref = comptime_value(s, factor, UNKNOWN);
        if (!integer(value_ref.type) || (value_ref.type & TAINT) ||
            !value_ref.bits || value_ref.bits > MAX_SPLIT)
            error(factor->token, "split requires a constant integer from 1 to %u", MAX_SPLIT);
        width = (unsigned)value_ref.bits;
    }
    if (reassociate && !width) error(reassociate, "reassociate requires split(n)");
    if (width && floating(type) && !reassociate)
        error(site, "a split floating reduction requires reassociate");
    return width;
}

static Ref reduction(Check *s, Token *site, Ref list, Node *options) {
    if (!sequence(list.type) || string(list.type)) error(site, "%s requires a list", site->text);
    Type type = element(list.type);
    unsigned op = is(site, "sum") ? SUM : is(site, "min") ? MINIMUM : MAXIMUM;
    if (op != SUM) {
        Node *key = NULL;
        for (Node *arg = options; arg; arg = arg->next) {
            if (!arg->name || !is(arg->name, "key") || key) error(arg->token, "%s takes only key", site->text);
            key = arg->a;
        }
        if (key || (!integer(type) && !floating(type) && !string(type)))
            return list_extreme(s, site, list, op == MAXIMUM, key);
    }
    if (!integer(type) && !floating(type) && !(op != SUM && string(type)))
        error(site, "cannot compute %s of %s", site->text, type_string(list.type));
    unsigned split = options ? reduction_width(s, site, type, options) : 0;
    int dst = slots(s, site, 1);
    Instruction *i = emit(s, site, REDUCE, dst, list.slot, 0, list.type | (op << 8) | (split << 16));
    if (op != SUM) fallible(s, i, NONE);
    else if (integer(type) && !(type & WRAP)) {
        i->reasons = 1u << P_OVERFLOW;
        fallible(s, i, PANIC);
    }
    return reference(dst, type);
}

static Record *callable_record(Type type) {
    Record *r = record(type);
    return r && r->callable ? r : NULL;
}

bool captures_block_context(Check *s, Type type) {
    Record *r = record(list_leaf(type));
    if (!r || r->view_of) return false;
    if (r->callable) return r->callable_context != s->instance->context;
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].type != type && captures_block_context(s, r->fields[j].type)) return true;
    return false;
}

static bool lambda_parameter(Function *f, Token *t) {
    for (Function *g = f->module->lambdas; g; g = g->next) {
        if (t < g->start || t >= g->end) continue;
        Function *at = g;
        while (at && at != f) at = at->owner;
        if (!at) continue;
        for (int j = 0; j < g->count - g->captures; ++j)
            if (is(t, g->params[j].name->text)) return true;
    }
    return false;
}

static bool borrowed_view(Type type) {
    Record *r = type >= 256 ? record(type) : NULL;
    return r && r->view_of;
}

static bool capturable(Type type) {
    if (integer(type) || floating(type) || unqualified(type) == BOOL || string(type) || table_type(type)) return true;
    if (borrowed_view(type)) return true;
    if (pointer_type(type)) return true;
    if (type & LIST) return capturable(list_leaf(type));
    Record *r = record(type);
    if (r && r->destroyers && !r->callable && !r->capability && !r->task && !r->worker) return true;
    if (!r || r->capability || r->view_of || r->destroyers || r->links || r->pool || r->task || r->worker)
        return false;
    for (int j = 0; j < r->count; ++j)
        if (!capturable(r->fields[j].type)) return false;
    return true;
}

static Token *capture_write(Function *f, Token *name, bool fields) {
    for (Token *t = f->start; t < f->end; ++t)
        if (is(t, name->text) && (assigned_name(t) || (fields && field_assigned_name(t))) && !lambda_parameter(f, t))
            return t;
    return NULL;
}

bool lambda_capture_written(Function *f, Token *name, bool fields) {
    if (capture_write(f, name, fields)) return true;
    Function *owner = f->owner;
    Token *end = owner && owner->end ? owner->end : f->module->tokens.data + f->module->tokens.count;
    for (Token *t = f->end; t < end; ++t)
        if (is(t, name->text) && (assigned_name(t) || (fields && field_assigned_name(t)))) return true;
    return false;
}

static void dereference_captures(Node *n, const Param *captures, int count) {
    for (; n; n = n->next) {
        if (n->kind == IDENT) {
            for (int j = 0; j < count; ++j) {
                if (!captures[j].reference || !is(n->token, captures[j].name->text)) continue;
                Node *inner = allocate(sizeof(Node));
                *inner = (Node){.kind = IDENT, .token = n->token};
                Node *next = n->next;
                *n = (Node){.kind = DEREFERENCE, .token = n->token, .a = inner, .next = next};
                break;
            }
            continue;
        }
        Node *children[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        for (size_t j = 0; j < sizeof(children) / sizeof(*children); ++j)
            if (children[j]) dereference_captures(children[j], captures, count);
    }
}

int lambda_capture_names(Function *f, LambdaCaptureVisible visible, void *context, Token **names) {
    int count = 0;
    for (Token *t = f->start; t < f->end; ++t) {
        if (t->kind != NAME || (t > f->start && is(t - 1, "."))) continue;
        if (is(t + 1, "=") && (is(t - 1, "(") || is(t - 1, ","))) continue;
        if (lambda_parameter(f, t) || !visible(context, t)) continue;
        bool seen = false;
        for (int j = 0; j < count && !seen; ++j) seen = is(t, names[j]->text);
        if (seen) continue;
        if (count + f->count >= MAX_ARGS) error(t, "too many captured variables");
        names[count++] = t;
    }
    return count;
}

static bool checked_capture_visible(void *context, Token *name) {
    return lookup(context, name, false) != NULL;
}

static void resolve_captures(Check *s, Function *f) {
    f->captures_resolved = true;
    Token *names[MAX_ARGS];
    int count = lambda_capture_names(f, checked_capture_visible, s, names);
    if (!count) return;
    Param *params = allocate((size_t)(f->count + count) * sizeof(Param));
    if (f->count) memcpy(params, f->params, (size_t)f->count * sizeof(Param));
    bool rewrite = false;
    for (int j = 0; j < count; ++j) {
        Variable *outer = lookup(s, names[j], false);
        Type type = outer->ref.type;
        bool scalar = integer(type) || floating(type) || unqualified(type) == BOOL;
        bool plain = !scalar && record(type) && !pointer_type(type) && plain_target(type);
        bool reference = outer->reference || ((scalar || plain) && lambda_capture_written(f, names[j], plain));
        params[f->count + j] = (Param){.name = names[j], .captured = true, .reference = reference};
        rewrite |= reference;
    }
    if (rewrite) dereference_captures(f->body, params + f->count, count);
    f->params = params;
    if (f->scheme) {
        TypePattern *patterns = allocate((size_t)(f->count + count) * sizeof(*patterns));
        memcpy(patterns, f->scheme->parameters, (size_t)f->count * sizeof(*patterns));
        for (int j = 0; j < count; ++j) patterns[f->count + j] = (TypePattern){0};
        f->scheme->parameters = patterns;
    }
    f->count += count;
    f->captures = count;
}

/* A closure has one nominal layout for its lexical function, capture
 * types and override context. The principal solver and concrete
 * construction both use this factory. A seed can precede installation
 * of the capture parameters in the original declaration. */
Record *closure_record_layout(Function *f, Context *context, const Param *params, const Type *types, int count) {
    Record *r = f->value_type;
    for (; r; r = r->next) {
        if (r->callable_context != context || r->count != count) continue;
        int j = 0;
        while (j < count && r->fields[j].type == types[j] && is(r->fields[j].name, params[j].name->text)) ++j;
        if (j == count) return r;
    }
    r = new_record(NULL, f->name);
    r->defined = true;
    r->callable = f;
    r->callable_context = context;
    if (count) {
        r->fields = allocate((size_t)count * sizeof(Field));
        for (int j = 0; j < count; ++j) {
            Type type = types[j];
            r->fields[j] = (Field){.name = params[j].name, .type = type};
            Record *inner = record(list_leaf(type));
            r->view_capture |= borrowed_view(list_leaf(type)) || (inner && inner->view_capture);
            if (linear(type) && !r->destroyers) {
                r->destroyers = allocate(sizeof(Destroyer));
                *r->destroyers = (Destroyer){.name = f->name, .function = f};
            }
        }
        r->count = count;
    }
    r->next = f->value_type;
    f->value_type = r;
    value_slots(r->type);
    return r;
}

static Record *capture_record(Check *s, Function *f, const Ref *values) {
    Type types[MAX_ARGS];
    for (int j = 0; j < f->captures; ++j) types[j] = values[j].type;
    return closure_record_layout(f, s->context, f->captures ? f->params + f->count - f->captures : NULL,
                                 types, f->captures);
}

Ref function_value(Check *s, Token *site, Function *f) {
    if (pure_clause(s)) error(site, "contract requires a pure expression");
    if (f->owner && !f->captures_resolved) resolve_captures(s, f);
    if (s->context) f = context_function(s, f);
    Ref values[MAX_ARGS];
    for (int j = 0; j < f->captures; ++j) {
        Param *param = f->params + f->count - f->captures + j;
        Token *name = param->name;
        Variable *v = lookup(s, name, false);
        if (!v) error(name, "captured name '%s' is not in scope where the lambda is created", name->text);
        if (v->generator) error(name, "a stored generator cannot be captured");
        Node *read = allocate(sizeof(Node));
        *read = (Node){.kind = IDENT, .token = name};
        bool owned = param->reference && f->moves_captures && !v->reference;
        if (owned) {
            Token *write = v->immutable ? capture_write(f, name, true) : NULL;
            if (write) error(write, "cannot change immutable binding '%s'", name->text);
            v->changed = true;
        }
        if (param->reference && !v->reference && !owned) {
            Token *write = v->immutable ? capture_write(f, name, true) : NULL;
            if (write) error(write, "cannot change immutable binding '%s'", name->text);
            Node *address = allocate(sizeof(Node));
            *address = (Node){.kind = ADDRESS_OF, .token = name, .a = read, .name = name};
            read = address;
        }
        if (borrowed_view(list_leaf(v->ref.type)) && !param->reference) {
            lookup(s, name, true);
            values[j] = v->ref;
        } else values[j] = value(s, read, UNKNOWN);
        if (param->reference && !owned) continue;
        if (!capturable(values[j].type))
            unsupported(name, format("capturing a %s variable in a lambda", type_string(values[j].type)));
        for (Loop *loop = s->loop; loop; loop = loop->outer) {
            bool outside = false;
            for (Variable *at = loop->scope; at && !outside; at = at->next) outside = at == v;
            if (outside && v->written_at > loop->entry_clock)
                unsupported(name, format("changing '%s' after a lambda captured it", name->text));
        }
        v->captured = true;
    }
    Record *r = capture_record(s, f, values);
    Receivers *loans[MAX_ARGS];
    int borrowed = 0;
    for (int j = 0; j < f->captures && s->loans; ++j) {
        Record *inner = record(list_leaf(values[j].type));
        if (!inner || !(inner->view_of || inner->view_capture)) continue;
        Receivers *owners = view_owners(s, lookup(s, f->params[f->count - f->captures + j].name, false));
        if (owners) loans[borrowed++] = owners;
    }
    s->capture_owners = merge_receivers(s, loans, borrowed);
    if (!f->captures) {
        Node *empty = allocate(sizeof(Node));
        *empty = (Node){.kind = CALL, .token = site};
        return aggregate(s, empty, r);
    }
    int dst = slots(s, site, r->slots);
    s->capture_slot = dst;
    for (int j = 0; j < r->count; ++j) {
        if (linear(values[j].type)) move_resource(s, f->params[f->count - f->captures + j].name, values[j]);
        emit(s, site, COPY, dst + r->fields[j].offset, values[j].slot, 0, values[j].type);
        if (pointer_type(values[j].type))
            remember_pointer(s, site, dst + r->fields[j].offset, pointer_value(s, values[j]).pointer);
        else if (s->instance->pointers)
            copy_pointers(s, site, dst + r->fields[j].offset, values[j].slot, values[j].type);
    }
    Ref result = reference(dst, r->type);
    for (int j = 0; j < f->captures; ++j) inherit_text_view_origins(&result, values[j]);
    return result;
}

Function *named_function(Check *s, Token *name) {
    Function *f = resolve(s->module, name);
    for (Import *i = s->module->imports; !f && i; i = i->next) {
        if (i->qualified || !i->module || !is(name, i->alias->text)) continue;
        use_import(s, i);
        f = resolve_public(i->module, name);
    }
    if (!f) return NULL;
    if (f->member || f->receiver || f->test || f->lemma || f->implicit)
        error(name, "'%s' cannot be used as a function value", name->text);
    return f;
}

static Ref invoke_value(Check *s, Node *n, Ref callee, Function *bound) {
    Record *r = callable_record(callee.type);
    if (!r) error(n->token, "cannot call a value of type %s", type_string(callee.type));
    s->callee_value = r;
    s->callee_ref = callee;
    s->callee_bound = bound;
    return invoke(s, n, r->callable, (Ref){0});
}

static Ref call_view(Check *s, Node *n, Ref view) {
    if (pure_clause(s)) error(n->token, "contract requires a pure expression");
    Record *base = record(view.type)->view_of;
    s->callee_bound = base->interface->members->signature;
    return invoke(s, n, callable_slot(base), view);
}

static Ref invoke_view(Check *s, Node *n, Variable *v, Variable *list) {
    Ref view = list ? read_view(s, n->a, list) : dynamic_receiver(s, v);
    if (!list) lookup(s, n->a->token, true);
    if (pure_clause(s)) error(n->token, "contract requires a pure expression");
    Record *base = record(view.type)->view_of;
    s->callee_bound = base->interface->members->signature;
    return invoke(s, n, callable_slot(base), view);
}

Ref call(Check *s, Node *n, Type expected) {
    Token *name = n->a->token;
    if (n->a->kind == INDEX) {
        Variable *list = named_view_list(s, n->a->a);
        if (list && callable_view_rule(element(list->ref.type))) return invoke_view(s, n, NULL, list);
    }
    if (n->a->kind != IDENT) {
        Ref callee = value(s, n->a, UNKNOWN);
        if (continuation_type(s->program, callee.type)) return continuation_resume(s, n, callee, expected);
        if (callable_view_rule(callee.type)) return call_view(s, n, callee);
        return invoke_value(s, n, callee, NULL);
    }
    Variable *local = lookup(s, name, false);
    if (s->program->continuation) {
        if (local && continuation_type(s->program, local->ref.type))
            return continuation_resume(s, n, value(s, n->a, UNKNOWN), expected);
        if (!local && continuation_field(s, name) >= 0) return continuation_resume(s, n, value(s, n->a, UNKNOWN), expected);
        if (!local && builtin_start(s->module, name)) return continuation_start(s, n);
        if (s->program->dispatch && continuation_dispatch_call(s, n)) return reference(0, VOID);
    }
    if (local && callable_view_rule(local->ref.type)) return invoke_view(s, n, local, NULL);
    if (local && callable_record(local->ref.type)) {
        Ref result = invoke_value(s, n, value(s, n->a, UNKNOWN), local->bound);
        BorrowedArgument *captured = NULL;
        if (s->loans) borrow(&captured, captured_views(s, n->a, reference(0, local->ref.type)), name);
        if (captured) retain_receivers(s, captured, true);
        return result;
    }
    if (is(name, "old") && s->contract) return old_value(s, n);
    if (is(name, "disjoint")) return disjoint_pointers(s, n);
    if (is(name, "free") && !resolve(s->module, name)) return free_node(s, n);
    Type constructor = n->a->type ? concrete_type(s, name, n->a->type) : type_name(name->text);
    if (!constructor && (s->bindings.scheme || s->module->type_rules)) constructor = bound_type(s, name);
    if (vector_type(constructor)) return vector_constructor(s, n, constructor);
    if (quantity(constructor)) {
        Ref value = single_argument(s, n, UNKNOWN);
        return convert(s, name, value, constructor, false);
    }
    Record *r = constructor ? record(constructor) : find_record(s->module, name);
    if (r && r->refinement) return convert(s, name, single_argument(s, n, UNKNOWN), r->type, false);
    if (r) {
        if (generic_record(r) && expected && record_model(record(expected)) == r)
            r = record(expected);
        if (r->capability || r->view_of) error(name, "cannot construct an opaque or borrowed type");
        if (r->module && r->module != s->module && private_name(r->name))
            error(name, "cannot construct a private type");
        Ref result = construct(s, n, r);
        result.type |= constructor & TAINT;
        return result;
    }
    int index;
    r = find_variant(s->module, name, &index);
    if (r) return variant_value(s, n, r, index, expected);
    Function *f = resolve(s->module, name);
    if (pure_clause(s)) {
        if (f) error(name, "contract requires a pure expression");
        for (Import *i = s->module->imports; i; i = i->next)
            if (!i->qualified && i->module && is(name, i->alias->text)) error(name, "contract requires a pure expression");
    }
    if (f && operator_function(f) && !is(name, "floordiv")) return named_operation(s, n, (Ref){0}, f);
    if (f && f->pauses && s->resumable && s->instance->function->resumable->started) return pausing_value(s, n, f);
    Ref inlined;
    if (f && !operator_function(f) && inline_aborting_value(s, n, f, &inlined)) return inlined;
    if (f && f->yields && !f->receiver && !f->member && !f->implicit && !f->test && !s->yielding && !s->resumable &&
        !operation_handled(s, hidden_token(name, "Yield")))
        return generator_value(s, n, f);
    if (f && !operator_function(f)) return invoke(s, n, f, (Ref){0});
    for (Import *i = s->module->imports; i; i = i->next) {
        if (i->qualified || !is(name, i->alias->text)) continue;
        use_import(s, i);
        if (i->standard && is(i->standard, "thread")) return thread_call(s, n, name);
        if (i->standard && is(i->standard, "db")) return memory_database(s, n);
        if (i->standard && is(i->standard, "notebook")) return display_call(s, n);
        if (i->module) {
            r = find_variant(i->module, name, &index);
            if (r) return variant_value(s, n, r, index, expected);
            Function *imported = resolve_public(i->module, name);
            if (imported && operator_function(imported)) return named_operation(s, n, (Ref){0}, imported);
            if (imported) return invoke(s, n, imported, (Ref){0});
        }
    }
    if (is(name, "join")) return thread_call(s, n, name);
    if (math_member(name)) return native_call(s, n, expected);
    if ((is(name, "list") || is(name, "sum")) && n->b && reverse_iterator_expression(n->b->a)) {
        if (n->b->next || n->b->name || n->b->mode)
            error(name, "reverse iterator consumption expects one positional argument");
        Token *item = hidden_token(name, "reverse item");
        Node expression = {.kind = IDENT, .token = item};
        Node generator = {.kind = GENERATOR, .token = name, .name = item, .a = &expression, .b = n->b->a};
        return is(name, "list") ? collect_generator(s, &generator, expected) : each(s, &generator, UNKNOWN);
    }
    if ((is(name, "list") || is(name, "sum")) && n->b && !n->b->name && !n->b->next && !n->b->mode &&
        (n->b->a->kind == CALL || n->b->a->kind == METHOD) && yielding_function(s, n->b->a)) {
        Token *item = hidden_token(name, "yielded item");
        Node expression = {.kind = IDENT, .token = item};
        Node generator = {.kind = GENERATOR, .token = name, .name = item, .a = &expression, .b = n->b->a};
        return is(name, "list") ? collect_generator(s, &generator, expected) : each(s, &generator, UNKNOWN);
    }
    if (is(name, "list")) {
        if (!n->b || n->b->name || n->b->next || n->b->a->kind != GENERATOR)
            error(name, "list requires one generator expression");
        return collect_generator(s, n->b->a, expected);
    }
    if (is(name, "sum")) {
        if (!n->b || n->b->name || n->b->mode) error(name, "sum requires a list or a generator");
        if (n->b->a->kind == GENERATOR) {
            if (n->b->next) error(n->b->next->token, "sum over a generator does not accept reduction options");
            return each(s, n->b->a, UNKNOWN);
        }
        if (n->b->a->kind == SPREAD) return reduction(s, name, single_argument(s, n, UNKNOWN), NULL);
        Ref list = value(s, n->b->a, UNKNOWN);
        return reduction(s, name, list, n->b->next);
    }
    if (is(name, "prefetch")) return prefetch(s, n);
    if (is(name, "stream")) return stream_store(s, n);
    if (is(name, "floordiv")) return floor_division(s, name, n->b);
    if (is(name, "rand")) return random_value(s, n);
    if (is(name, "chaos")) return simulation_fault(s, n);
    if (is(name, "sleep")) return time_call(s, n, name);
    if (is(name, "print")) return print_call(s, n);
    if (is(name, "read_line")) return input_call(s, n, 0);
    if (is(name, "read_int")) return input_call(s, n, I32);
    if (is(name, "panic") || is(name, "err")) {
        unsigned outcome = is(name, "panic") ? PANIC : ERROR;
        Token *built_in = constructed_name(n);
        Type made = built_in && !lookup(s, built_in, false) ? constructed_failure(s->module, built_in, outcome) : UNKNOWN;
        if (made && made < 256) {
            Instruction *failure = emit(s, name, FAIL, 0, 0, 0, 0);
            failure->reasons = 1u << made;
            fallible(s, failure, outcome);
            return reference(0, NEVER);
        }
        Ref msg = made ? reference(constant(s, name, U8, 0).slot, made) : single_argument(s, n, UNKNOWN);
        if (msg.type >= 256 && record(msg.type)) {
            if (s->guards) check_escape(s, name, msg.type, msg.slot);
            fallible(s, emit(s, name, FAIL, 0, msg.slot, 0, (uint64_t)msg.type << 32), outcome);
            return reference(0, NEVER);
        }
        msg = convert(s, name, msg, STR, false);
        // A failure transports whole text, not a borrowed view. The
        // rule is identical on every target; explicit copy may be
        // optimized only when its independent storage is unobservable.
        if (msg.text_view || text_view_type(msg.type))
            error(name, "a string failure requires whole text; use copy(view) to transfer independent owned text");
        if (s->guards) check_escape(s, name, msg.type, msg.slot);
        fallible(s, emit(s, name, FAIL, 0, msg.slot, 0, outcome), outcome);
        return reference(0, NEVER);
    }
    if (unqualified(constructor) == STR) {
        Ref v = single_argument(s, n, UNKNOWN);
        if (wide_string(v.type)) return transcode(s, name, v, STR);
        if (!string(v.type)) v = format_value(s, name, v);
        if (unqualified(v.type) != STR) v.access = TEXT_READ;
        v.type = constructor | (v.type & TAINT);
        if (v.text_view || text_view_type(constructor)) return immutable_text_view(s, v, v);
        return v;
    }
    if (string(constructor)) {
        Ref v = single_argument(s, n, UNKNOWN);
        if (!string(v.type)) error(name, "expected a string");
        if (wide_string(v.type) || wide_string(constructor)) return transcode(s, name, v, constructor);
        int dst = slots(s, name, 1);
        Type type = constructor | (v.type & TAINT);
        if (type_concrete_subtype(v.type, type)) return convert(s, name, v, type, false);
        fallible(s, emit(s, name, STRING_OP, dst, v.slot, 0, VALIDATE | (type << 8)), ERROR);
        Ref result = reference(dst, type);
        return v.text_view || text_view_type(type) ? immutable_text_view(s, result, v) : result;
    }
    if (is(name, "copy")) {
        Ref v = single_argument(s, n, expected);
        return snapshot(s, name, v, true);
    }
    if (is(name, "len")) error(name, "use value.len() to measure a sequence");
    if (constructor) error(name, "use (%s) value for a cast", name->text);
    if (captured_name(s, name)) unsupported(name, "capturing an enclosing variable in a lambda");
    error(name, "undefined function '%s'", name->text);
}

static Ref string_method(Check *s, Node *n, Ref v) {
    Token *t = n->name;
    if (is(t, "reversed") && string(v.type)) {
        if (n->b) error(t, "expected no arguments");
        if (v.known && !s->unevaluated) {
            size_t length = v.text->imm, width = text_width(v.type);
            constant_work(s, t, length * width);
            unsigned char *data = allocate(length * width + width);
            reverse_text(data, (const unsigned char *)v.text->text, length, v.type);
            return text_value(s, t, whole_text_type(v.type), (char *)data, length);
        }
        int dst = slots(s, t, 1);
        fallible(s, emit(s, t, STRING_OP, dst, v.slot, 0, TEXT_REVERSED | (v.type << 8)), ERROR);
        return reference(dst, whole_text_type(v.type));
    }
    static const char *const names[] = {
        "upper", "lower", "strip", "lstrip", "rstrip", "startswith", "endswith",
        "split", "join", "replace", "lines"
    };
    int op = 0;
    while (op <= LINES && !is(t, names[op])) ++op;
    if (op > LINES) error(t, "unknown method '%s' on %s", t->text, type_string(v.type));
    if (op == JOIN ? !string(element(v.type)) || !(v.type & LIST) : !string(v.type))
        error(t, "invalid receiver for '%s'", t->text);
    Type result = op == JOIN ? whole_text_type(element(v.type)) : whole_text_type(v.type);
    Ref arg = {0}, extra = {0};
    if (op <= LOWER || op == LINES) {
        if (n->b) error(t, "expected no arguments");
        if (op == LINES) result = immutable_text_type(result) | LIST;
    } else if (op <= RSTRIP) {
        if (n->b) arg = single_argument(s, n, v.type);
    } else if (op == JOIN && !n->b) {
        arg = text_value(s, t, result, "", 0);
    } else if (op == REPLACE || op == SPLIT) {
        if (!n->b || n->b->name || (n->b->next && (n->b->next->next ||
            (n->b->next->name && (op != SPLIT || !is(n->b->next->name, "maxsplit"))))))
            error(t, "invalid arguments to '%s'", t->text);
        arg = value(s, n->b->a, v.type);
        if (n->b->next) extra = value(s, n->b->next->a, op == SPLIT ? I32 : v.type);
        else if (op == REPLACE) error(t, "replace requires a replacement");
        else extra = constant(s, t, I32, UINT64_MAX);
        if (op == SPLIT) result = immutable_text_type(result) | LIST;
    } else {
        arg = single_argument(s, n, result);
        if (op == STARTS || op == ENDS) {
            result = BOOL | (v.type & TAINT);
            if (v.known && arg.known && !s->unevaluated) {
                size_t len = arg.text->imm;
                if (len > v.text->imm) return constant(s, t, result, false);
                size_t width = text_width(v.type);
                constant_work(s, t, len * width);
                size_t offset = op == STARTS ? 0 : v.text->imm - len;
                return constant(s, t, result, !len || !memcmp(v.text->text + offset * width, arg.text->text, len * width));
            }
        }
    }
    int dst = slots(s, t, 1);
    Instruction *i = emit(s, t, STRING_OP, dst, v.slot, arg.slot, op | (v.type << 8));
    i->c = extra.slot;
    if (unqualified(result) != BOOL) fallible(s, i, ERROR);
    Ref out = reference(dst, result);
    if (op >= STRIP && op <= RSTRIP) return immutable_text_view(s, out, v);
    if (op == SPLIT || op == LINES) {
        Ref view_source = immutable_text_view(s, reference(v.slot, v.type), v);
        inherit_text_view_origins(&out, view_source);
    }
    return out;
}

static bool list_mutator(Token *t) {
    return is(t, "append") || is(t, "extend") || is(t, "clear") || is(t, "sort") ||
           is(t, "reverse") || is(t, "insert") || is(t, "remove") || is(t, "pop");
}

static void sort_options(Check *s, Token *t, Node *args, Type type) {
    s->sort_key = NULL;
    s->sort_reverse = false;
    for (Node *arg = args; arg; arg = arg->next) {
        if (arg->name && is(arg->name, "key") && !s->sort_key) s->sort_key = arg->a;
        else if (arg->name && is(arg->name, "reverse")) {
            Ref reverse = value(s, arg->a, BOOL);
            if (unqualified(reverse.type) != BOOL || !reverse.known)
                error(arg->a->token, "reverse must be true or false at compile time");
            s->sort_reverse = reverse.bits != 0;
        } else error(arg->token, "%s takes only key and reverse", t->text);
    }
    if (list_depth(type) > 1 && !s->sort_key)
        error(t, "ordering is not defined for %s, sort it with a key", type_string(element(type)));
}

static void remember_list_temporary(Check *s, Ref result) {
    if (!s->statement_depth || !owned_type(result.type) || text_view_type(result.type)) return;
    ListTemporary *temporary = allocate(sizeof(*temporary));
    *temporary = (ListTemporary){s->list_temporaries, result.slot};
    s->list_temporaries = temporary;
}

static Ref change_list(Check *s, Node *n) {
    Token *t = n->name;
    ListPlace place = list_place(s, n->a, LIST_RESIZE);
    Ref v = place.target;
    if (v.shape && !is(t, "sort") && !is(t, "reverse")) error(t, "a fixed array cannot change size");
    if (is(t, "clear")) {
        if (n->b) error(t, "clear takes no arguments");
        mutate_list(s, t, &place, NEW_LIST, 0, 0, 0, 0);
        if (!place.count) {
            place.root->ref.text_owner = 0;
            place.root->ref.text_origins = NULL;
        }
    } else if (is(t, "append") || is(t, "extend")) {
        bool extend = is(t, "extend");
        Ref item;
        if (!extend && row_record(v.type)) {
            if (!n->b || n->b->next || n->b->name) error(t, "expected one positional argument");
            item = row_value(s, n->b->a, element(v.type));
        } else item = single_argument(s, n, extend ? v.type : element(v.type));
        if (!extend && string(element(v.type)) && !text_view_type(element(v.type)) && item.text_view)
            error(t, "string view cannot be stored in a whole string list; use copy(view)");
        inherit_text_view_origins(&place.root->ref, item);
        mutate_list(s, t, &place, extend ? EXTEND : APPEND, item.slot, 0, 0, ERROR);
    } else if (is(t, "sort") || is(t, "reverse")) {
        if (n->b && is(t, "reverse")) error(t, "expected no arguments");
        if (is(t, "sort")) sort_options(s, t, n->b, v.type);
        if (s->sort_key && !row_record(v.type)) {
            Ref ordered = sorted_copy(s, t, v);
            mutate_list(s, t, &place, NEW_LIST, 0, 0, 0, 0);
            mutate_list(s, t, &place, EXTEND, ordered.slot, 0, 0, ERROR);
        } else {
            bool flip = s->sort_reverse && !row_record(v.type);
            mutate_list(s, t, &place, is(t, "sort") ? SORT : REVERSE, 0, 0, 0, ERROR);
            if (flip) mutate_list(s, t, &place, REVERSE, 0, 0, 0, ERROR);
        }
        s->sort_key = NULL;
        s->sort_reverse = false;
    } else if (is(t, "insert") || is(t, "remove") || (is(t, "pop") && n->b)) {
        bool insert = is(t, "insert");
        if (!n->b || n->b->name || (insert ? !n->b->next || n->b->next->name || n->b->next->next : n->b->next != NULL))
            error(t, "expected %s for %s", insert ? "an index and a value" : "one index", t->text);
        place.root->borrowed = true;
        bool relative;
        Ref index = index_value(s, n->b->a, &relative);
        unsigned flags = relative ? RELATIVE : 0;
        if (insert) {
            Ref item = row_record(v.type) ? row_value(s, n->b->next->a, element(v.type)) :
                       value(s, n->b->next->a, element(v.type));
            if (string(element(v.type)) && !text_view_type(element(v.type)) && item.text_view)
                error(t, "string view cannot be stored in a whole string list; use copy(view)");
            inherit_text_view_origins(&place.root->ref, item);
            mutate_list(s, t, &place, INSERT, index.slot, item.slot, flags, ERROR | PANIC);
        } else {
            int dst = slots(s, t, value_slots(element(v.type)));
            mutate_list(s, t, &place, REMOVE, dst, index.slot, flags, ERROR | PANIC);
            Ref result = reference(dst, element(v.type));
            if (type_contains_text_views(result.type)) inherit_text_view_origins(&result, place.root->ref);
            remember_list_temporary(s, result);
            return result;
        }
    } else {
        int dst = slots(s, t, value_slots(element(v.type)));
        Type item = element(v.type);
        bool length_only = !place.count && !place.entry && !place.row && !row_record(v.type) &&
                           list_depth(v.type) == 1 && (integer(item) || floating(item) || unqualified(item) == BOOL);
        mutate_list(s, t, &place, POP, dst, 0, 0, length_only ? PANIC : ERROR | PANIC);
        Ref result = reference(dst, item);
        if (type_contains_text_views(result.type)) inherit_text_view_origins(&result, place.root->ref);
        remember_list_temporary(s, result);
        return result;
    }
    return reference(0, VOID);
}

static Ref integer_parser(Check *s, Node *n, Type type) {
    Token *t = n->name;
    Quantity *q = quantity(type);
    if (q && (!is(t, "parse") || !integer(q->scalar))) error(t, "expected an integer quantity parser");
    Ref source = single_argument(s, n, STR | TAINT);
    int suffix = 0;
    if (q) {
        const char *name = unit_name(q->unit);
        suffix = text_value(s, t, ASCII, (char *)name, strlen(name)).slot;
    }
    int dst = slots(s, t, 1);
    Instruction *op = emit(s, t, PARSE_INT, dst, source.slot, suffix, q ? q->scalar : type);
    op->reasons = 1u << E_INTEGER;
    fallible(s, op, ERROR);
    return reference(dst, type);
}

Ref method(Check *s, Node *n, Type expected) {
    Token *t = n->name;
    Function *pausing = s->program->continuation ? pausing_method(s, n) : NULL;
    if (pausing) return pausing_value(s, n, pausing);
    if (!s->yielding && !s->resumable && !is(t, "next") && !operation_handled(s, hidden_token(t, "Yield"))) {
        Function *paused = yielding_function(s, n);
        if (paused) return generator_value(s, n, paused);
    }
    bool named = n->a->kind == IDENT;
    if (named && quantity(n->a->type)) return integer_parser(s, n, n->a->type);
    Variable *list = n->a->kind == INDEX ? named_view_list(s, n->a->a) : NULL;
    if (named || list) {
        Variable *v = named ? lookup(s, n->a->token, false) : list;
        if (v && v->generator) return next_range_generator(s, n, v);
        if (v && named && generator_of(v->ref.type)) return next_paused_generator(s, n, v);
        if (v && named && pool_layout(v->ref.type)) return reset_arena(s, n, v);
        if (v && v->atomic) return atomic_method(s, n, v, NULL);
        if (!v && named && s->module->atomics) {
            AtomicCell *cell = global_atomic(s->module, n->a->token);
            if (cell) return atomic_method(s, n, NULL, cell);
        }
        if (is(n->token, "->")) error(n->token, "expected an atomic pointer");
        Ref dynamic = list ? read_view(s, n->a, list) : dynamic_receiver(s, v);
        if (dynamic.type) {
            Record *base = record(dynamic.type)->view_of;
            Function *f = base->interface ? interface_method(base, t) : find_method(base, t);
            if (f && !operator_function(f) && !updates_receiver(f) && !private_name(f->name)) {
                if (pure_clause(s))
                    error(t, "contract requires a pure method");
                if (!list) lookup(s, n->a->token, true);
                return invoke(s, n, f, dynamic);
            }
            if (list || v->ref.type == dynamic.type) error(t, "unknown or private dynamic method '%s'", t->text);
        }
        if (v && view_list(v->ref.type)) {
            if (is(t, "append") && callable_view_rule(list_leaf(v->ref.type)))
                return append_view(s, n, v);
            if (!is(t, "len") && callable_view_rule(list_leaf(v->ref.type)))
                unsupported(t, "this change to a list with a declared function type, use append, an index or a new list");
            if (!is(t, "len")) error(t, "a dynamic view list only supports read-only access");
            if (n->b) error(t, "len takes no arguments");
            lookup(s, n->a->token, true);
            int dst = slots(s, t, 1);
            emit(s, t, LENGTH, dst, v->ref.slot, 0, 0);
            return reference(dst, I32);
        }
        if (!v && is(n->a->token, "clock")) {
            bool imported = false;
            for (Import *i = s->module->imports; i; i = i->next)
                if (i->qualified && is(i->alias, "clock")) imported = true;
            if (!imported) return time_call(s, n, t);
        }
        if (!v && is(n->a->token, "thread")) {
            bool imported = false;
            for (Import *i = s->module->imports; i; i = i->next)
                if (i->qualified && is(i->alias, "thread")) imported = true;
            if (!imported) return thread_call(s, n, t);
        }
        Type type = type_name(n->a->token->text);
        if (!type && is(t, "parse")) type = bound_type(s, n->a->token);
        if (is(t, "parse") && (integer(type) || quantity(type))) return integer_parser(s, n, type);
        if (!v && integer(type) && is(t, "read_int")) return input_call(s, n, type);
        for (Import *i = s->module->imports; i; i = i->next) {
            if (!i->qualified || !is(n->a->token, i->alias->text)) continue;
            use_import(s, i);
            if (i->standard && is(i->standard, "math")) return native_call(s, n, expected);
            if (pure_clause(s))
                error(t, "contract requires a pure method");
            if (i->standard && is(i->standard, "thread")) return thread_call(s, n, t);
            if (i->standard && is(i->standard, "stdlib")) {
                if (is(t, "rand")) return random_value(s, n);
                unsupported(t, "stdlib member");
            }
            if (i->standard && is(i->standard, "db")) {
                if (is(t, "memory")) return memory_database(s, n);
                unsupported(t, "db member");
            }
            if (i->standard && is(i->standard, "notebook")) {
                if (is(t, "show")) return display_call(s, n);
                unsupported(t, "notebook member");
            }
            if (!i->module && is(t, "print")) return print_call(s, n);
            if (!i->module && is(t, "read_line")) return input_call(s, n, 0);
            if (i->standard && is(i->standard, "stdio") && is(t, "read_int")) return input_call(s, n, I32);
            if (i->module) {
                for (Record *r = i->module->records; r; r = r->next)
                    if (is(t, r->name->text) && !private_name(r->name)) return construct(s, n, r);
                int index;
                Record *variant = find_variant(i->module, t, &index);
                if (variant && !private_name(variant->name) && !private_name(variant->fields[index].name))
                    return variant_value(s, n, variant, index, expected);
            }
            Function *f = i->module ? resolve_public(i->module, t) : NULL;
            if (!f) error(t, "unknown or private member '%s'", t->text);
            if (operator_function(f)) return named_operation(s, n, (Ref){0}, f);
            return invoke(s, n, f, (Ref){0});
        }
    }
    if (is(t, "items") && !n->b && table_type(stored_type(s, n->a)) && table_item(stored_type(s, n->a)))
        return table_items(s, n, (Ref){0});
    if (list_mutator(t)) {
        Node *base = n->a;
        while (base->kind == INDEX) base = base->a;
        Type type = stored_type(s, base);
        if ((type & LIST) || (base != n->a && table_type(type) && (table_item(type) & LIST)))
            return change_list(s, n);
    }
    bool temporary = is(t, "len") || is(t, "count") || is(t, "index") ||
                     is(t, "startswith") || is(t, "endswith");
    Ref v = temporary ? temporary_value(s, n->a, UNKNOWN) :
            is(t, "tag") && !n->b ? variant_source(s, n->a, UNKNOWN) : value(s, n->a, UNKNOWN);
    v = refined_value(v);
    if (quantity(v.type)) return quantity_method(s, n, v);
    if (table_type(v.type)) {
        if (is(t, "join")) {
            Type item = table_item(v.type);
            if (!string(item ? item : table_key(v.type))) error(t, "join requires a collection of strings");
            return string_method(s, n, table_column_list(s, t, v, item != 0));
        }
        return table_method(s, n, v);
    }
    if (vector_type(v.type)) return vector_method(s, n, v);
    Record *r = record(v.type);
    if (r) {
        if (r->tag_type && is(t, "tag") && !n->b) return variant_key(s, t, v);
        if (r->tuple && is(t, "len") && !n->b) return constant(s, t, I32, r->count);
        if (pure_clause(s))
            error(t, "contract requires a pure method");
        if (r->capability) return database_method(s, n, v);
        Function *f = find_method(r, t);
        if (f && operator_function(f) && !updates_receiver(f) &&
            (f->member->overload || r->base || (n->b && !n->b->name)))
            return named_operation(s, n, v, f);
        if (f && (f->module == s->module || !private_name(f->name))) {
            if (updates_receiver(f)) error(t, "a mutating member requires assignment syntax");
            return invoke(s, n, f, v);
        }
        int index = r->tag_type || r->capability ? -1 : lookup_field(r, t);
        Record *stored = index < 0 ? NULL : record(r->fields[index].type);
        if (stored && stored->callable) return invoke_value(s, n, field_value(s, v, t), NULL);
        if (index >= 0 && !f && callable_view_rule(r->fields[index].type))
            return call_view(s, n, field_value(s, v, t));
        if (index >= 0 && !f)
            error(t, "field '%s' of %s holds %s, not a function value", t->text, record_name(r),
                  type_string(r->fields[index].type));
        error(t, "unknown or private method '%s' on %s", t->text, record_name(r));
    }
    if (!sequence(v.type)) error(t, "cannot call '%s' on %s", t->text, type_string(v.type));
    if (is(t, "len")) {
        if (n->b) error(t, "len takes no arguments");
        if ((v.type & LIST) && v.shape) return constant(s, t, I32 | (v.type & TAINT), v.shape);
        if (string(v.type) && v.known) return constant(s, t, I32 | (v.type & TAINT), v.text->imm);
        int dst = slots(s, t, 1);
        emit(s, t, LENGTH, dst, v.slot, 0, 0);
        return reference(dst, I32 | (v.type & TAINT));
    }
    if (is(t, "index") || is(t, "count")) {
        if (is(t, "count") && byte_string(v.type) && !v.known && n->b && !n->b->next && !n->b->name &&
            n->b->a && n->b->a->kind == LITERAL && n->b->a->token->kind == STRING && n->b->a->token->length == 1) {
            int dst = slots(s, t, 1);
            unsigned byte_value = (unsigned char)n->b->a->token->text[0];
            emit(s, t, COUNT, dst, v.slot, 0, v.type | (byte_value << 8));
            return reference(dst, I32 | (v.type & TAINT));
        }
        Type type = byte_string(v.type) ? STR | (v.type & TAINT) : wide_string(v.type) ? v.type : element(v.type);
        Ref needle = single_argument(s, n, type);
        if (row_record(v.type) || nested_rows(v.type)) return row_search(s, t, v, needle, is(t, "index") ? FIND : COUNT);
        if (string(v.type) && v.known && needle.known && !s->unevaluated)
            return constant_search(s, t, v, needle, is(t, "index") ? FIND : COUNT);
        int dst = slots(s, t, 1);
        Instruction *i = emit(s, t, is(t, "index") ? FIND : COUNT, dst, v.slot, needle.slot, v.type);
        if (i->op == FIND) fallible(s, i, NONE);
        return reference(dst, I32 | (v.type & TAINT));
    }
    if (string(v.type) || is(t, "join")) return string_method(s, n, v);
    if (is(t, "sum") || is(t, "min") || is(t, "max")) return reduction(s, t, v, n->b);
    int dst = slots(s, t, 1);
    if (list_depth(v.type) > 1 && is(t, "sort"))
        error(t, "ordering is not defined for %s", type_string(element(v.type)));
    if (is(t, "reversed") && (v.type & LIST)) {
        if (n->b) error(t, "expected no arguments");
        Record *row = row_record(v.type);
        Ref result = reference(dst, v.type);
        if (row) {
            fallible(s, row_instruction(s, t, row, ROW_CLONE, dst, v.slot, 0, 0), ERROR);
            fallible(s, row_update(s, t, result, REVERSE, 0, 0, 0), ERROR);
        } else {
            fallible(s, emit(s, t, CLONE, dst, v.slot, 0, v.type), ERROR);
            fallible(s, emit(s, t, REVERSE, dst, 0, 0, v.type), ERROR);
        }
        inherit_text_view_origins(&result, v);
        return result;
    }
    if (is(t, "sorted")) {
        sort_options(s, t, n->b, v.type);
        Record *row = row_record(v.type);
        if (row) {
            Ref result = reference(dst, v.type);
            fallible(s, row_instruction(s, t, row, ROW_CLONE, dst, v.slot, 0, 0), ERROR);
            fallible(s, row_update(s, t, result, SORT, 0, 0, 0), ERROR);
            s->sort_key = NULL;
            s->sort_reverse = false;
            inherit_text_view_origins(&result, v);
            return result;
        }
        if (s->sort_key) {
            Ref ordered = sorted_copy(s, t, v);
            s->sort_key = NULL;
            s->sort_reverse = false;
            return ordered;
        }
        fallible(s, emit(s, t, CLONE, dst, v.slot, 0, v.type), ERROR);
        fallible(s, emit(s, t, SORT, dst, 0, 0, v.type), ERROR);
        if (s->sort_reverse) fallible(s, emit(s, t, REVERSE, dst, 0, 0, v.type), ERROR);
        s->sort_reverse = false;
        Ref result = reference(dst, v.type);
        inherit_text_view_origins(&result, v);
        return result;
    }
    if (list_mutator(t)) error(t, "mutating method requires a named list");
    error(t, "unknown list method '%s'", t->text);
}
