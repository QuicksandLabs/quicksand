#include "principal.h"
#include "check.h"
#include "arguments.h"
#include "incremental.h"
#include "context.h"
#include "context_db.h"
#include "pipeline.h"
#include "effects.h"
#include "members.h"
#include "links.h"
#include "parallel_loop.h"
#include "native_pins.h"
#include "native_ops.h"
#include "native_target.h"
#include "numeric.h"
#include "sim_actions.h"
#include "rows.h"
#include <string.h>

#include "type_solver.h"
#include "principal_spread.h"
#include "principal_outputs.h"
#include "quantity.h"
#include "unit_scale.h"

enum { PRINCIPAL_DEPTH = 64, INLINE_LOCALS = 8 };

typedef struct FlowBinding {
    Token *name;
    unsigned type, iteration_source; // term ID plus one; zero for ordinary bindings
    const struct FlowBinding *previous;
    Node *constant;
    bool writable, table_value, fixed, fuel, text_readonly;
    uint8_t output;
    Type atomic;
} FlowBinding;

static const FlowBinding *local_binding(const FlowBinding *binding, Token *name) {
    for (; binding; binding = binding->previous)
        if (is(name, binding->name->text)) return binding;
    return NULL;
}

static bool principal_atom(Type type) {
    if (pool_layout(type) || vector_type(type) || quantity(type) || integer(type) || type_atom_set(unqualified(type)) || string(type) || type_plain_list(type) || view_list(type) || pointer_type(type) ||
        (table_type(type) && !open_type(type)))
        return true;
    Record *view = record(type);
    return view && view->type == type && (view->view_of || view->tag_type || view->tuple || view->module ||
           (view->worker && !view->scoped_worker)) && !view->capability;
}

static bool plain_binding(Node *n) {
    return n->kind == ASSIGN && n->mode <= 3 &&
           (!n->name || is(n->name, "scalar") || register_token(n->name)) && !n->bound &&
           (!n->type || principal_atom(n->type) || open_type(n->type) || callable_view_rule(list_leaf(n->type))) && n->a->kind == IDENT && !is(n->a->token, "_");
}

static int scope_parameter(Function *f, Token *name) {
    for (int i = 0; i < f->count; ++i)
        if (is(name, f->params[i].name->text)) return i;
    return -1;
}

typedef struct OperatorSpecialization {
    Function *function;
    const Type *arguments;
    unsigned count;
    TypeTermId signature;
    struct OperatorSpecialization *next;
} OperatorSpecialization;

typedef struct PrincipalMethod {
    TypeTermId receiver, arrow;
    const Function *signature;
    struct PrincipalMethod *next;
} PrincipalMethod;

typedef struct PrincipalCallable {
    TypeTermId arrow;
    Function *function;
    const TypeTermId *captures;
    const bool *writable;
    Module *output_scope;
    bool called, output, contextual, root_context;
    struct PrincipalCallable *next;
} PrincipalCallable;

typedef struct PrincipalOpenCall {
    Function *function;
    TypeTermId application;
    struct PrincipalOpenCall *next;
} PrincipalOpenCall;

typedef enum { PRINCIPAL_DB_GET, PRINCIPAL_DB_PUT, PRINCIPAL_DB_TRANSACTION, PRINCIPAL_DB_ONLY, PRINCIPAL_DB_RESTRICT } PrincipalDatabaseKind;
typedef struct PrincipalDatabaseCall {
    PrincipalDatabaseKind kind;
    TypeTermId requirement, result, arguments[3], body;
    EffectRowId effects;
    Type row;
    Token *name, *site;
    Module *module;
    bool read_only;
    struct PrincipalDatabaseCall *next;
} PrincipalDatabaseCall;

typedef struct PrincipalKeywordFallback PrincipalKeywordFallback;

typedef struct {
    TypeSolver *solver;
    Program *program;
    Function *root;
    Context *context;
    OperatorSpecialization *operators;
    PrincipalMethod *methods;
    PrincipalCallable *callables;
    PrincipalOpenCall *open_calls;
    PrincipalKeywordFallback *keyword_fallbacks;
    PrincipalDatabaseCall *database_calls;
    bool cyclic, concrete;
} Inference;

typedef struct {
    TypeTermId result;
    bool used;
} PrincipalExit;

typedef struct PrincipalScope {
    Function *function;
    const struct PrincipalScope *parent;
    const FlowBinding *locals;
    TypeTermId *cycle;
    const TypeTermId *formals;
    PrincipalExit *early_return;
    Context *context, *entered; // here and at the start; meaningful when in_context
    const Node *statement; // evaluated without using its value
    EffectRowId effects;   // of the code here, inside any handler or scheduler
    EffectRowId outcomes;  // of the whole function
    EffectRowId threads;   // of the workers this thread.scope joins
    TypeTermId post_result, output_result, constructor_result;
    uint64_t dimensions, all_outputs, assigned_outputs;
    Reason contract;
    unsigned profile;
    int default_before;
    bool in_default, in_loop, contextual, handler_context_known, in_context, in_scheduler, in_threads;
    TypeTermId parameters[MAX_ARGS];
} PrincipalScope;

/* Ordinary receiver storage is local to the method. Resolve only an
 * accessible named field, after the caller checks lexical shadowing. */
static Field *ordinary_receiver_field(Function *f, Token *site) {
    if (!instance_method(f) || !f->count || f->member ||
        linear(f->receiver->type) || f->receiver->view_of) return NULL;
    for (int j = 0; j < f->receiver->count; ++j) {
        Field *field = &f->receiver->fields[j];
        if (!is(site, field->name->text)) continue;
        if (field->merged || (private_name(field->name) && field->scope != f->module)) return NULL;
        return field;
    }
    return NULL;
}

static bool principal_writable_root(const PrincipalScope *scope, Node *root) {
    while (root->kind == INDEX || root->kind == FIELD) root = root->a;
    if (root->kind == DEREFERENCE) return true;
    if (root->kind != IDENT) return false;
    const FlowBinding *local = local_binding(scope->locals, root->token);
    if (local) return local->writable;
    if (scope_parameter(scope->function, root->token) >= 0) return !constant_name(root->token);
    Field *field = ordinary_receiver_field(scope->function, root->token);
    return field && !constant_name(field->name) && !view_list(field->type) && !text_view_type(field->type);
}

struct PrincipalKeywordFallback {
    TypeTermId requirement, fallback_result, return_target;
    const PrincipalScope *scope;
    Node *fallback;
    unsigned depth;
    bool evaluated, accepts_return;
    PrincipalKeywordFallback *next;
};

static const FlowBinding *retain_flow(const FlowBinding *source) {
    FlowBinding *first = NULL, *last = NULL;
    for (; source; source = source->previous) {
        FlowBinding *copy = allocate(sizeof(*copy));
        *copy = *source;
        copy->previous = NULL;
        if (last) last->previous = copy;
        else first = copy;
        last = copy;
    }
    return first;
}

static const PrincipalScope *retain_keyword_scope(const PrincipalScope *scope, Token *site, unsigned depth) {
    if (!scope) return NULL;
    if (depth >= PRINCIPAL_DEPTH) error(site, "principal keyword fallback scope nesting limit reached");
    PrincipalScope *copy = allocate(sizeof(*copy));
    *copy = *scope;
    copy->parent = retain_keyword_scope(scope->parent, site, depth + 1);
    copy->locals = retain_flow(scope->locals);
    if (scope->early_return) copy->early_return = allocate(sizeof(*copy->early_return));
    if (scope->formals) {
        unsigned count = scope->function->scheme->count;
        TypeTermId *formals = allocate(count * sizeof(*formals));
        memcpy(formals, scope->formals, count * sizeof(*formals));
        copy->formals = formals;
    }
    return copy;
}

static Function *find_function(Program *p, const char *name, Token *site) {
    Function *f = NULL;
    for (Function *candidate = p->root->functions; candidate; candidate = candidate->next) {
        if (candidate->receiver || candidate->test || !is(candidate->name, name)) continue;
        if (f) error(site ? site : candidate->name, "ambiguous principal inference selection '%s'", name);
        f = candidate;
    }
    return f;
}

static bool type_call_name(Function *f, Token *name) {
    if (find_type_rule(f->module, name)) return true;
    if (f->scheme)
        for (unsigned j = 0; j < f->scheme->count; ++j)
            if (is(name, f->scheme->formals[j].name->text)) return true;
    return false;
}

/*
 * Resolve only plain calls. Context providers, methods, overloads, constructors
 * and builtins continue to be resolved by the ordinary checker.
 */
static Function *plain_call(Function *caller, const FlowBinding *locals, Node *call) {
    Module *module = caller->module;
    if (call->a->kind != IDENT || call->a->type) return NULL;
    Token *receiver = call->a->token;
    if (scope_parameter(caller, receiver) >= 0 || local_binding(locals, receiver) ||
        type_call_name(caller, receiver)) return NULL;
    int variant;
    if (call->kind == CALL) {
        if (type_name(receiver->text) || is(receiver, "disjoint") || find_record(module, receiver) ||
            find_variant(module, receiver, &variant)) return NULL;
        Function *f = resolve(module, receiver);
        if (f) return operator_function(f) ? NULL : f;
        if (is(receiver, "free")) return NULL;
        for (Import *it = module->imports; it; it = it->next) {
            if (it->qualified || !is(receiver, it->alias->text)) continue;
            if (it->standard) return NULL;
            if (!it->module) continue;
            if (find_variant(it->module, receiver, &variant)) return NULL;
            f = resolve_public(it->module, receiver);
            if (f) return operator_function(f) ? NULL : f;
        }
    } else if (call->kind == METHOD && is(call->token, ".") && !type_name(receiver->text) &&
               !global_atomic(module, receiver)) {
        for (Import *it = module->imports; it; it = it->next) {
            if (!it->qualified || !is(receiver, it->alias->text)) continue;
            if (it->standard || !it->module || find_record(it->module, call->name) ||
                find_variant(it->module, call->name, &variant)) return NULL;
            Function *f = resolve_public(it->module, call->name);
            return f && !operator_function(f) ? f : NULL;
        }
    }
    return NULL;
}

static TypeTermId concrete_shape(Inference *s, Type type, Module *scope, Token *site, unsigned depth);
static TypeTermId callable_shape(Inference *s, const TypeRule *view, Module *scope, Token *site, unsigned depth);
static TypeTermId callable_shape_formals(Inference *s, const TypeRule *view, Module *scope, Token *site,
                                         unsigned depth, const TypeTermId *formals);
static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent,
                               unsigned depth, const TypeTermId *captures, const bool *capture_writable);
static unsigned infer_function_bound(Inference *s, Function *f, const PrincipalScope *parent,
                                     unsigned depth, const TypeTermId *captures, const bool *capture_writable,
                                     const TypeTermId *explicit_formals, unsigned explicit_count);

static PrincipalCallable *known_callable(const Inference *s, TypeTermId arrow) {
    for (PrincipalCallable *entry = s->callables; entry; entry = entry->next)
        if (entry->arrow == arrow) return entry;
    return NULL;
}

static TypeTermId remember_callable(Inference *s, TypeTermId arrow, Function *f,
                                    const TypeTermId *captures, const bool *writable, bool contextual, bool root_context) {
    PrincipalCallable *known = known_callable(s, arrow);
    if (known) {
        known->contextual |= contextual;
        known->root_context &= root_context;
        return arrow;
    }
    if (f->captures && !captures) return arrow;
    PrincipalCallable *entry = allocate(sizeof(*entry));
    *entry = (PrincipalCallable){.arrow = arrow, .function = f, .contextual = contextual,
                                 .root_context = root_context, .next = s->callables};
    if (f->captures) {
        TypeTermId *terms = allocate((size_t)f->captures * sizeof(*terms));
        memcpy(terms, captures, (size_t)f->captures * sizeof(*terms));
        entry->captures = terms;
        if (writable) {
            bool *rights = allocate((size_t)f->captures * sizeof(*rights));
            memcpy(rights, writable, (size_t)f->captures * sizeof(*rights));
            entry->writable = rights;
        }
    }
    s->callables = entry;
    return arrow;
}

typedef struct PrincipalSummary {
    Type result;
    unsigned effects;
    PrincipalReasons arrivals;
    bool open;
    size_t payload_count;
    OutcomeAlternative payloads[];
} PrincipalSummary;

static bool summary_scalar(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static bool closed_summary_declaration(Program *p, Function *f) {
    if (p->skip_type_seed || p->contexts || p->cpu_regions || p->library ||
        f->implicit || f->test || f->receiver || f->owner || f->captures || f->scheme ||
        f->targets || f->result_names || f->transaction || f->parallel ||
        f->count > MAX_ARGS || (f->constraint && (f->constraint->settings || f->constraint->mocks)))
        return false;
    for (int j = 0; j < f->count; ++j) {
        Param *param = &f->params[j];
        if (!summary_scalar(param->type) || param->value || param->copy || param->reference ||
            param->rest || param->shape || param->atomic) return false;
    }
    return true;
}

static bool closed_summary_arguments(Program *p, Function *f, const Type *args, Context *context) {
    if (context || !closed_summary_declaration(p, f)) return false;
    for (int j = 0; j < f->count; ++j)
        if (args[j] != f->params[j].type) return false;
    return true;
}

static unsigned declared_reasons(const Function *f);

static TypeTermId instantiate_closed_summary(Inference *s, Function *f, Token *site) {
    const PrincipalSummary *summary = f->principal_summary;
    TypeTermId args[MAX_ARGS];
    for (int j = 0; j < f->count; ++j)
        args[j] = type_atom(s->solver, f->params[j].type, site);
    EffectRowId effects = type_effect_row(s->solver, site);
    type_effect_restore(s->solver, effects, summary->effects, summary->open, summary->arrivals);
    if (f->result || f->outcomes || (f->scheme && f->scheme->result))
        type_signature_outcomes(s->solver, effects, declared_reasons(f), f->outcome_row, site);
    for (size_t j = 0; j < summary->payload_count; ++j)
        type_payload_add(s->solver, effects, summary->payloads[j].family,
                         type_atom(s->solver, summary->payloads[j].payload, site), site);
    return type_function(s->solver, args, (unsigned)f->count,
                         type_atom(s->solver, summary->result, site), effects, site);
}

static void remember_closed_summary(Inference *s, Function *f, const Type *args, Context *context,
                                    Type result, EffectRowId effects) {
    if (s->cyclic || f->principal_summary || !closed_summary_arguments(s->program, f, args, context) ||
        (!summary_scalar(result) && result != VOID && result != NEVER)) return;
    size_t count = 0;
    for (const TypeOutcomeTerm *payload = type_payloads(s->solver, effects); payload; payload = payload->next) {
        if (!payload->arrival.known || payload->arrival.deferred || payload->arrival.hidden ||
            payload->arrival.left || payload->arrival.maybe_left || !type_single_atom(s->solver, payload->payload)) return;
        ++count;
    }
    PrincipalSummary *summary = allocate(sizeof(*summary) + count * sizeof(*summary->payloads));
    summary->result = result;
    summary->effects = type_effects(s->solver, effects, &summary->open);
    summary->arrivals = type_effect_arrivals(s->solver, effects, &summary->open);
    summary->payload_count = count;
    size_t j = 0;
    for (const TypeOutcomeTerm *payload = type_payloads(s->solver, effects); payload; payload = payload->next)
        summary->payloads[j++] = (OutcomeAlternative){.family = payload->family,
            .payload = type_single_atom(s->solver, payload->payload)};
    f->principal_summary = summary;
}

static TypeTermId named_type(Inference *s, const PrincipalScope *scope, Function *f, Token *site,
                             unsigned depth) {
    for (const PrincipalScope *current = scope; current; current = current->parent) {
        if (current->function != f) continue;
        if (scope->handler_context_known && current->handler_context_known && s->program->contexts &&
            current->context != function_context(s->program, f, scope->context)) continue;
        if (current->in_default) unsupported(site, "recursive default arguments in principal inference");
        if (!current->cycle) unsupported(site, "recursive inference without a provisional function");
        s->cyclic = true;
        // Another context is another instance, with failures of its own.
        if (current->in_context && (!scope->in_context ||
                                    function_context(s->program, f, scope->context) != current->entered))
            type_effect_open(s->solver, current->outcomes, ~0u);
        if (!*current->cycle) {
            TypeTermId result = type_variable(s->solver, site);
            *current->cycle = type_function(s->solver, current->parameters,
                                           (unsigned)(f->count - f->captures), result, current->outcomes, site);
        }
        return *current->cycle;
    }
    // A fully closed scalar signature is itself a solved algebraic scheme.
    // Instantiate its result and effects rather than recursively rebuilding
    // its entire dependency graph at every use.
    if (s->concrete && f->principal_summary && closed_summary_declaration(s->program, f))
        return instantiate_closed_summary(s, f, site);
    return infer_function(s, f, scope, depth + 1, NULL, NULL);
}

static void quantity_conversion_effect(TypeSolver *s, TypeTermId actual, TypeTermId target, EffectRowId row) {
    const TypeTerm *formal = type_term(s, target);
    if (formal->kind != ATOM_SHAPE || !quantity(formal->atom)) return;
    const TypeTerm *value = type_term(s, actual);
    Type source = value->kind == ATOM_SHAPE || value->kind == LITERAL_SHAPE ? value->atom : UNKNOWN;
    if (source != formal->atom && source != NEVER) type_effect_open(s, row, PANIC_MASK);
}

static TypeTermId symbolic_operation(Inference *s, const PrincipalScope *scope, Operator op,
                                     TypeTermId left, TypeTermId right, bool binary, Token *site) {
    // Bounds, overload bodies, and failure handling depend on checked lowering.
    unsigned result = type_operator(s->solver, op, left, right, binary, scope->function->module, site);
    type_operator_lowered(s->solver, scope->effects);
    return result;
}

static bool builtin_named(Function *f, const FlowBinding *locals, Node *n, const char *name_text) {
    if (n->kind != CALL || n->a->kind != IDENT || n->a->type || !is(n->a->token, name_text)) return false;
    Token *name = n->a->token;
    Module *module = f->module;
    int variant;
    if (scope_parameter(f, name) >= 0 || local_binding(locals, name) || type_call_name(f, name) ||
        resolve(module, name) || find_record(module, name) || find_variant(module, name, &variant)) return false;
    for (Import *it = module->imports; it; it = it->next)
        if (!it->qualified && is(it->alias, name_text)) return false;
    return true;
}

static Token *principal_math_member(const PrincipalScope *scope, Node *n) {
    if ((n->kind != CALL && n->kind != METHOD) || n->a->kind != IDENT || n->a->type) return NULL;
    Token *receiver = n->a->token;
    Token *name = n->kind == METHOD ? n->name : receiver;
    if (!math_member(name) || scope_parameter(scope->function, receiver) >= 0 ||
        local_binding(scope->locals, receiver)) return NULL;
    if (builtin_named(scope->function, scope->locals, n, name->text)) return name;
    if (n->kind == CALL && (resolve(scope->function->module, receiver) || type_call_name(scope->function, receiver) ||
                           find_record(scope->function->module, receiver))) return NULL;
    for (Import *import = scope->function->module->imports; import; import = import->next)
        if (import->qualified == (n->kind == METHOD) && import->standard &&
            is(import->standard, "math") && is(import->alias, receiver->text)) return name;
    return NULL;
}

/* Standard-library imports use the same declared builtin signatures as
 * their implicit names. Resolve an ordinary lexical binding, record or
 * source function first, and never interpret a source-module import as a
 * standard-library member. */
static Token *principal_standard_call(const PrincipalScope *scope, Node *n,
                                      const char *standard, const char *member) {
    if (builtin_named(scope->function, scope->locals, n, member)) return n->a->token;
    if ((n->kind != CALL && n->kind != METHOD) || n->a->kind != IDENT || n->a->type) return NULL;
    Token *receiver = n->a->token, *name = n->kind == METHOD ? n->name : receiver;
    if (!is(name, member) || scope_parameter(scope->function, receiver) >= 0 ||
        local_binding(scope->locals, receiver)) return NULL;
    Module *module = scope->function->module;
    int variant;
    if (n->kind == CALL && (resolve(module, receiver) || type_call_name(scope->function, receiver) ||
        find_record(module, receiver) || find_variant(module, receiver, &variant))) return NULL;
    for (Import *import = module->imports; import; import = import->next)
        if (import->qualified == (n->kind == METHOD) && is(import->alias, receiver->text))
            return import->standard && is(import->standard, standard) ? name : NULL;
    return NULL;
}

/* Qualified standard-library names and the clock/thread namespaces obey
 * ordinary lexical shadowing. A different explicit import overrides the
 * implicit namespace. */
static bool principal_namespace(const PrincipalScope *scope, Node *n, const char *standard, bool implicit) {
    if (n->kind != METHOD || n->a->kind != IDENT || n->a->type ||
        scope_parameter(scope->function, n->a->token) >= 0 || local_binding(scope->locals, n->a->token)) return false;
    for (Import *import = scope->function->module->imports; import; import = import->next)
        if (import->qualified && is(import->alias, n->a->token->text))
            return import->standard && is(import->standard, standard);
    return implicit && is(n->a->token, standard);
}

/* The function that answers rand() or print() here instead of the system. */
static Function *request_provider(const Inference *s, const PrincipalScope *scope, Node *n, Token *random) {
    if (!s->program->contexts || !scope->in_context) return NULL;
    if (random) return slot_provider(scope->context, RANDOM_SLOT, random);
    Token *name = principal_standard_call(scope, n, "stdio", "print");
    return name ? slot_provider(scope->context, IO_SLOT, name) : NULL;
}

/* Where the context is not known, any provider in the program may answer. */
static bool provider_unknown(Inference *s, const PrincipalScope *scope, unsigned slot) {
    if (scope->in_context || !slot_provided(s->program, slot)) return false;
    type_effect_open(s->solver, scope->effects, ~0u);
    return true;
}

/* A simulated system answers with fewer failures than the real one. */
static void system_request(Inference *s, const PrincipalScope *scope, unsigned effect,
                           unsigned reasons, unsigned simulated) {
    type_effect_add(s->solver, scope->effects, 1u << effect, false);
    if (scope->in_context) {
        type_reason_add(s->solver, scope->effects, simulated_context(scope->context) ? simulated : reasons);
        return;
    }
    unsigned certain = simulated_program(s->program) ? simulated : reasons;
    type_effect_open(s->solver, scope->effects, reasons & ~certain);
    type_reason_defer(s->solver, scope->effects, certain);
}

static unsigned expression_type(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth);
static unsigned principal_thread_start(Inference *s, const PrincipalScope *scope, Node *n, Token *site, unsigned depth);
static unsigned principal_stream_store(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth);
static unsigned principal_output_call(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth);

// A nominal pointee application can bind a type variable through any
// invariant application argument. No value conversion supplies that binding.
static bool principal_pointee_anchors(Type type, Type variable, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) return false;
    if (type == variable) return true;
    if (list_depth(type)) return principal_pointee_anchors(list_leaf(type), variable, depth + 1);
    if (pointer_type(type)) return principal_pointee_anchors(pointee(type), variable, depth + 1);
    if (!open_type(type)) return false;
    Record *r = record(type);
    const RecordApplication *app = r ? r->application : NULL;
    for (unsigned j = 0; app && j < app->count; ++j)
        if (principal_pointee_anchors(app->arguments[j], variable, depth + 1)) return true;
    return false;
}

static TypeTermId principal_argument(Inference *s, Function *f, TypeTermId callee, unsigned index,
                                     TypeTermId value, Token *site) {
    if (f->scheme && f->scheme->parameters[index].variable) {
        const TypeTerm *t = type_term(s->solver, value);
        // A by-type argument uses the representation inferred before conversion.
        unsigned formal = type_arguments_of(type_term(s->solver, callee))[index];
        // A pointer parameter anchors a shared by-type variable before
        // literal conversion, irrespective of argument order.
        Type variable = f->scheme->parameters[index].variable;
        if (t->kind == LITERAL_SHAPE && !list_depth(variable)) {
            for (int j = 0; j < f->count; ++j) {
                Type pointer = f->scheme->parameters[j].application;
                if (pointer_type(pointer) && principal_pointee_anchors(pointee(pointer), variable, 0)) {
                    type_require_storage(s->solver, value, formal, site, STORE_CONVERTIBLE);
                    return formal;
                }
            }
        }
        if (t->kind == LITERAL_SHAPE) value = type_atom(s->solver, t->atom, site);
        type_require_subtype(s->solver, formal, value, site);
    }
    return value;
}

typedef struct {
    TypeTermId values[MAX_ARGS];
    Token *names[MAX_ARGS];
    bool from_spread[MAX_ARGS];
    unsigned count;
} PrincipalExtras;

typedef struct {
    TypeTermId values[MAX_ARGS];
    PrincipalExtras *positional, *keywords;
    bool filled[MAX_ARGS], from_spread[MAX_ARGS];
    Token *sites[MAX_ARGS];
    unsigned explicit_formals;
    Type rest_hint;
    EffectRowId effects;
    int position;
    bool named;
} PrincipalArguments;

static Type principal_atomic(const PrincipalScope *scope, Token *name, bool *indirect) {
    *indirect = false;
    const FlowBinding *local = local_binding(scope->locals, name);
    if (local) return local->atomic;
    int at = scope_parameter(scope->function, name);
    if (at >= 0) {
        if (scope->in_default && at >= scope->default_before)
            error(name, "a default cannot use a later parameter");
        Type type = scope->function->params[at].atomic;
        *indirect = type != UNKNOWN;
        return type;
    }
    AtomicCell *cell = global_atomic(scope->function->module, name);
    return cell ? cell->type : UNKNOWN;
}

static TypeTermId principal_atomic_argument(Inference *s, const PrincipalScope *scope, Node *arg, Type expected) {
    if (scope->contract) error(arg->token, "an atomic borrow needs an executable body");
    bool address = arg->kind == ADDRESS_OF;
    if (address ? !arg->name : arg->kind != IDENT) error(arg->token, "expected an atomic address");
    Token *name = address ? arg->name : arg->token;
    bool indirect;
    Type actual = principal_atomic(scope, name, &indirect);
    if (!actual) error(name, "expected an atomic address");
    if (indirect == address)
        error(name, indirect ? "cannot take the address of an atomic pointer" : "use '&' to borrow an atomic");
    if (actual != expected) error(name, "expected a pointer to atomic %s", type_string(expected));
    return type_atom(s->solver, ATOMIC_REF, name);
}

static TypeTermId rest_element(Inference *s, TypeTermId list, Token *site) {
    const TypeTerm *term = type_term(s->solver, list);
    if (term->kind == LIST_SHAPE) return term->result;
    if (term->kind == ATOM_SHAPE && type_plain_list(term->atom))
        return type_atom(s->solver, element(term->atom), site);
    unsupported(site, "this typed rest layout in principal inference");
}

static int argument_position(Function *f, PrincipalArguments *actual, Token *name, Token *site) {
    if (!name && actual->named) error(site, "positional argument after named argument");
    if (name) actual->named = true;
    int position = parameter_index(f, name, site, 0, actual->position);
    if (!name) ++actual->position;
    return position;
}

static void rest_literal_hint(Inference *s, PrincipalArguments *actual, TypeTermId value,
                              TypeTermId expected, Token *site) {
    const TypeTerm *term = type_term(s->solver, value);
    Type hint = term->atom;
    Node *literal = term->literal;
    if (literal->kind == UNARY) literal = literal->a;
    if (literal->token->kind == REAL) hint = F64;
    if (!actual->rest_hint || hint == F64) actual->rest_hint = hint;
    else if (actual->rest_hint != F64 && integer(actual->rest_hint) && integer(hint))
        actual->rest_hint = type_concrete_join(actual->rest_hint, hint, site);
    type_require_store(s->solver, value, expected, site);
}

static void put_extra_argument(PrincipalExtras **slot, TypeTermId term, Token *name, Token *site, bool spread) {
    if (!*slot) *slot = allocate(sizeof(**slot));
    PrincipalExtras *extras = *slot;
    unsigned j = 0;
    if (name) {
        for (; j < extras->count; ++j) {
            if (!is(name, extras->names[j]->text)) continue;
            break;
        }
    } else j = extras->count;
    RestSlotAction action = rest_slot_action(j, extras->count, MAX_ARGS,
                                             j < extras->count && extras->from_spread[j]);
    if (action == REST_DUPLICATE) error(site, "parameter '%s' supplied twice", name->text);
    if (action == REST_LIMIT) error(site, "too many arguments after spreading");
    if (action == REST_APPEND) ++extras->count;
    extras->values[j] = term;
    extras->names[j] = name;
    extras->from_spread[j] = spread;
}

static void put_term_argument(Inference *s, Function *f, TypeTermId callee, PrincipalArguments *actual,
                              int position, TypeTermId term, Token *name, Token *site, bool named_spread) {
    if (f->params[position].rest == POSITIONAL_REST || f->params[position].rest == KEYWORD_REST) {
        PrincipalExtras **slot = f->params[position].rest == KEYWORD_REST ? &actual->keywords : &actual->positional;
        put_extra_argument(slot, term, name, site, named_spread);
        return;
    }
    if (f->params[position].rest == TYPED_REST) {
        TypeTermId list = type_arguments_of(type_term(s->solver, callee))[position];
        TypeTermId expected = rest_element(s, list, site);
        const TypeTerm *source = type_term(s->solver, term);
        bool generic = f->scheme && f->scheme->parameters[position].variable;
        if (generic && source->kind == LITERAL_SHAPE &&
            type_term(s->solver, expected)->kind == VARIABLE_SHAPE) {
            rest_literal_hint(s, actual, term, expected, site);
        } else if (generic && source->kind != LITERAL_SHAPE)
            type_require_same(s->solver, term, expected, site);
        else type_require_subtype(s->solver, term, expected, site);
        return;
    }
    if (actual->filled[position] && !actual->from_spread[position])
        error(site, "parameter '%s' supplied twice", f->params[position].name->text);
    if (f->params[position].shape && !(f->params[position].shape & SHAPE_VARIABLE)) {
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[position];
        TypeTermId guard = type_fixed_guard(s->solver, formal, actual->effects, site);
        type_require_subtype(s->solver, term, guard, site);
        term = formal; // representation after the checked call boundary
    }
    Record *refinement = record(f->params[position].type);
    if (refinement && refinement->refinement && !refinement->distinct) {
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[position];
        TypeTermId guard = type_refinement_guard(s->solver, formal, actual->effects, site);
        type_require_subtype(s->solver, term, guard, site);
        term = formal;
    }
    Type param_type = f->params[position].type;
    const TypeTerm *source = type_term(s->solver, term);
    if (view_list(param_type) && !(source->kind == LIST_SHAPE && source->fresh)) {
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[position];
        type_require_storage(s->solver, term, formal, site, STORE_VIEW_LIST_BORROW);
        term = formal;
    }
    Record *dynamic = record(param_type);
    if (dynamic && dynamic->view_of && !dynamic->view_of->interface) {
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[position];
        type_require_storage(s->solver, term, formal, site, STORE_DYNAMIC_BORROW);
        term = formal;
    }
    if (linked_pointer(param_type) && !(param_type & OPTIONAL_POINTER)) {
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[position];
        term = type_link_presence(s->solver, term, formal, f->module, site);
    }
    actual->values[position] = term;
    actual->filled[position] = true;
    actual->from_spread[position] = named_spread;
    actual->sites[position] = site;
}

static void put_argument(Inference *s, const PrincipalScope *scope, Function *f, TypeTermId callee,
                         PrincipalArguments *actual, Node *value, Token *name, Token *site, unsigned depth, bool spread) {
    int position = argument_position(f, actual, name, site);
    Type atomic = f->params[position].atomic;
    TypeTermId term = atomic ? principal_atomic_argument(s, scope, value, atomic) :
                              expression_type(s, scope, value, depth + 1);
    if (f->params[position].shape && value->kind == ARRAY && value->a) {
        uint32_t length = 0;
        for (Node *item = value->a; item; item = item->next) ++length;
        term = type_fixed_list(s->solver, term, type_size(s->solver, length, site), site);
    }
    put_term_argument(s, f, callee, actual, position, term, name, site, spread && name);
}

static bool project_tuple_spread(Inference *s, TypeTermId spread, Token *site, TypeTermId *fields,
                                 Token **names, unsigned *count) {
    TypeTermId witness;
    if (type_tuple_lower(s->solver, spread, &witness)) {
        const TypeTerm *term = type_term(s->solver, witness);
        *count = term->count;
        Token *const *labels = term->tuple_names;
        if (*count > MAX_ARGS) error(site, "too many spread arguments");
        for (unsigned j = 0; j < *count; ++j) {
            fields[j] = type_arguments_of(term)[j];
            names[j] = labels ? labels[j] : NULL;
        }
        if (witness != spread) {
            for (unsigned j = 0; j < *count; ++j) fields[j] = type_variable(s->solver, site);
            TypeTermId requirement = labels ? type_named_tuple_shape(s->solver, fields, names, *count, site) :
                                              type_positional_spread_shape(s->solver, fields, *count, site);
            type_require_subtype(s->solver, spread, requirement, site);
        }
        return true;
    }
    Type atom = type_single_atom(s->solver, spread);
    Record *tuple = record(atom);
    if (!tuple || tuple->type != atom || !tuple->tuple) return false;
    if (tuple->count > MAX_ARGS) error(site, "too many spread arguments");
    *count = (unsigned)tuple->count;
    for (unsigned j = 0; j < *count; ++j) {
        Field *field = &tuple->fields[j];
        fields[j] = type_atom(s->solver, field->type, site);
        names[j] = field->name;
    }
    return true;
}

static bool put_tuple_spread(Inference *s, Function *f, TypeTermId callee, PrincipalArguments *actual,
                             TypeTermId spread, Token *site) {
    TypeTermId fields[MAX_ARGS];
    Token *names[MAX_ARGS];
    unsigned count;
    if (!project_tuple_spread(s, spread, site, fields, names, &count)) return false;
    for (unsigned j = 0; j < count; ++j) {
        int position = argument_position(f, actual, names[j], site);
        put_term_argument(s, f, callee, actual, position, fields[j], names[j], site, names[j] != NULL);
    }
    return true;
}

static bool supported_principal_scheme(const Function *f, uint64_t *dimensions);

/* The concrete call binds a generic parameter from its supplied
 * arguments before evaluating defaults. A default literal must then fit
 * that representation; it is not a second independent by-type witness.
 * Preserve ordinary literal inference when the default itself is the
 * first source of the type argument. */
static bool anchored_default_literal(Inference *s, Function *f, const PrincipalArguments *actual,
                                     int index, int visible) {
    if (!f->scheme) return false;
    Type variable = f->scheme->parameters[index].variable;
    if (!variable || list_depth(variable) || pointer_type(variable) ||
        type_term(s->solver, actual->values[index])->kind != LITERAL_SHAPE) return false;
    for (int j = 0; j < visible; ++j) {
        if (j == index || !actual->filled[j] || f->params[j].rest) continue;
        TypePattern pattern = f->scheme->parameters[j];
        if ((pattern.variable && principal_pointee_anchors(pattern.variable, variable, 0)) ||
            (pattern.application && principal_pointee_anchors(pattern.application, variable, 0))) return true;
    }
    return false;
}

static unsigned finish_term_arguments(Inference *s, const PrincipalScope *scope, Function *f, TypeTermId callee,
                                      PrincipalArguments *actual, Token *site, TypeTermId *args,
                                      unsigned depth, const PrincipalCallable *closure) {
    PrincipalScope defaults = {.function = f, .parent = scope, .in_default = true, .effects = actual->effects,
                               .context = scope ? scope->context : s->context,
                               .contextual = scope ? scope->contextual : s->program->contexts != NULL,
                               .in_context = scope ? scope->in_context : !s->program->contexts,
                               .handler_context_known = scope ? scope->handler_context_known : !s->program->contexts};
    bool default_dimensions = false;
    int visible = f->count - f->captures;
    if (closure)
        for (int j = 0; j < f->captures; ++j) defaults.parameters[visible + j] = closure->captures[j];
    for (int j = 0; j < visible; ++j) {
        if (f->params[j].rest == TYPED_REST) {
            actual->filled[j] = true;
            actual->values[j] = type_arguments_of(type_term(s->solver, callee))[j];
            type_effect_add(s->solver, actual->effects, 0, true);
        }
        if (f->params[j].rest == POSITIONAL_REST || f->params[j].rest == KEYWORD_REST) {
            const PrincipalExtras *extras = f->params[j].rest == KEYWORD_REST ? actual->keywords : actual->positional;
            actual->filled[j] = true;
            actual->sites[j] = site;
            actual->values[j] = type_named_tuple_shape(s->solver, extras ? extras->values : NULL,
                                                       extras ? extras->names : NULL, extras ? extras->count : 0, site);
        }
        bool omitted = !actual->filled[j];
        if (omitted) {
            Param *param = &f->params[j];
            if (!param->value) error(site, "missing argument '%s'", param->name->text);
            defaults.default_before = j;
            if (!default_dimensions) {
                default_dimensions = true;
                (void)supported_principal_scheme(f, &defaults.dimensions);
            }
            TypeTermId value = expression_type(s, &defaults, param->value, depth + 1);
            if (param->shape && param->value->kind == ARRAY && param->value->a) {
                uint32_t length = 0;
                for (Node *item = param->value->a; item; item = item->next) ++length;
                value = type_fixed_list(s->solver, value, type_size(s->solver, length, param->name), param->name);
            }
            put_term_argument(s, f, callee, actual, j, value, NULL, param->name, false);
        }
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[j];
        if (f->params[j].rest != TYPED_REST) {
            TypeTermId rest = f->rest && f->scheme && f->scheme->parameters[f->rest - 1].variable ?
                type_arguments_of(type_term(s->solver, callee))[f->rest - 1] : UINT32_MAX;
            if (rest != UINT32_MAX && rest_element(s, rest, site) == formal &&
                type_term(s->solver, formal)->kind == VARIABLE_SHAPE &&
                type_term(s->solver, actual->values[j])->kind == LITERAL_SHAPE) {
                rest_literal_hint(s, actual, actual->values[j], formal, actual->sites[j]);
                actual->values[j] = formal;
            } else if (actual->explicit_formals && f->scheme && f->scheme->parameters[j].variable &&
                       !pointer_type(f->scheme->parameters[j].variable) && !list_depth(f->scheme->parameters[j].variable) &&
                       variable_index(f->scheme->parameters[j].variable) < actual->explicit_formals &&
                       type_term(s->solver, actual->values[j])->kind == LITERAL_SHAPE) {
                // The explicit receiver application fixes this variable.
                // A literal must fit that storage, not infer a new default.
                type_require_storage(s->solver, actual->values[j], formal, actual->sites[j], STORE_CONVERTIBLE);
                actual->values[j] = formal;
            } else if (omitted && anchored_default_literal(s, f, actual, j, visible)) {
                type_require_storage(s->solver, actual->values[j], formal, actual->sites[j], STORE_CONVERTIBLE);
                actual->values[j] = formal;
            } else actual->values[j] = principal_argument(s, f, callee, (unsigned)j, actual->values[j], actual->sites[j]);
        }
        quantity_conversion_effect(s->solver, actual->values[j], formal, actual->effects);
        if (f->params[j].copy) type_require_copy(s->solver, actual->values[j], actual->effects, actual->sites[j]);
        defaults.parameters[j] = formal;
        args[j] = actual->values[j];
    }
    if (actual->rest_hint)
        type_default_atom(s->solver, rest_element(s, actual->values[f->rest - 1], site), actual->rest_hint);
    return (unsigned)visible;
}

// Complete a spread against a resolved formal signature. This is shared
// by ordinary named calls and deferred higher-order application constraints.
static bool put_spread_requirement(Inference *s, Function *f, TypeTermId callee,
                                   PrincipalArguments *actual, TypeTermId spread, Token *site,
                                   unsigned trailing, bool exact_trailing) {
    if (put_tuple_spread(s, f, callee, actual, spread, site)) return true;
    if (f->rest && f->params[f->rest - 1].rest == TYPED_REST &&
        actual->position >= f->rest - 1 && !actual->named) {
        TypeTermId formal = type_arguments_of(type_term(s->solver, callee))[f->rest - 1];
        TypeTermId item = rest_element(s, formal, site);
        TypeTermId requirement = type_rest_spread(s->solver, formal, item,
            f->scheme && f->scheme->parameters[f->rest - 1].variable, site);
        type_require_subtype(s->solver, spread, requirement, site);
        ++actual->position;
        return true;
    }
    // The remaining tuple arity is known only when every parameter is
    // mandatory and the suffix has a definite number of positional items.
    if (!f->rest && !f->keywords && !actual->named && exact_trailing) {
        int visible = f->count - f->captures;
        unsigned remaining;
        bool exact = actual->position <= visible;
        for (int j = actual->position; j < visible; ++j)
            if (f->params[j].value || actual->filled[j]) exact = false;
        if (exact && principal_spread_arity((unsigned)visible, (unsigned)actual->position, trailing, &remaining)) {
            TypeTermId items[MAX_ARGS];
            for (unsigned j = 0; j < remaining; ++j) {
                items[j] = type_variable(s->solver, site);
                int position = argument_position(f, actual, NULL, site);
                put_term_argument(s, f, callee, actual, position, items[j], NULL, site, false);
            }
            TypeTermId tuple = type_positional_spread_shape(s->solver, items, remaining, site);
            type_require_subtype(s->solver, spread, tuple, site);
            return true;
        }
    }
    return false;
}

static unsigned named_arguments(Inference *s, const PrincipalScope *scope, Function *f, TypeTermId callee,
                                Node *call, TypeTermId *args, unsigned depth, const PrincipalCallable *closure) {
    PrincipalArguments actual = {.effects = scope->effects};
    if (is_constructor(f) && generic_record(f->receiver)) {
        Record *explicit_type = record(call->a->type);
        if (explicit_type && explicit_type != f->receiver && record_model(explicit_type) == f->receiver)
            actual.explicit_formals = model_scheme(f->receiver)->count;
    }
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->mode) unsupported(arg->token, "these argument qualifiers in principal inference");
        Node *value = arg->a;
        if (value->kind == SPREAD) {
            for (int j = 0; j < f->count; ++j)
                if (f->params[j].atomic) unsupported(arg->token, "an argument spread on an atomic borrow call");
            if (arg->name) unsupported(arg->token, "a named spread in principal inference");
            if (value->a->kind == TUPLE || (f->rest && f->params[f->rest - 1].rest == TYPED_REST && value->a->kind == ARRAY &&
                actual.position >= f->rest - 1)) {
                for (Node *item = value->a->a; item; item = item->next) {
                    Node *expression = value->a->kind == TUPLE ? item->a : item;
                    put_argument(s, scope, f, callee, &actual, expression,
                                 value->a->kind == TUPLE ? item->name : NULL, item->token, depth, true);
                }
                continue;
            }
            TypeTermId spread = expression_type(s, scope, value->a, depth + 1);
            unsigned trailing = 0;
            bool exact_trailing = true;
            for (Node *following = arg->next; following && exact_trailing; following = following->next) {
                if (following->name || following->mode || following->a->kind == SPREAD || trailing == MAX_ARGS)
                    exact_trailing = false;
                else ++trailing;
            }
            if (put_spread_requirement(s, f, callee, &actual, spread, arg->token, trailing, exact_trailing))
                continue;
            unsupported(arg->token, "this argument spread in principal inference");
        } else {
            put_argument(s, scope, f, callee, &actual, value, arg->name, arg->token, depth, false);
        }
    }
    return finish_term_arguments(s, scope, f, callee, &actual, call->token, args, depth, closure);
}

typedef struct {
    FlowBinding values[MAX_ARGS];
    const FlowBinding *scope;
    unsigned count;
} PatternScope;

static void principal_pattern(Inference *s, const PrincipalScope *scope, PatternScope *bindings,
                              Node *pattern, TypeTermId subject, bool nested, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) error(pattern->token, "principal pattern nesting limit reached");
    if (pattern->kind == IDENT && is(pattern->token, "_")) return;
    if (literal(pattern)) {
        unsigned value = expression_type(s, scope, pattern, depth + 1);
        type_require_store(s->solver, value, subject, pattern->token);
        return;
    }
    if (nested && pattern->kind == IDENT) {
        Token *name = pattern->token;
        if (bindings->count == MAX_ARGS || scope_parameter(scope->function, name) >= 0 ||
            local_binding(bindings->scope, name))
            unsupported(name, "this match binding in principal inference");
        unsigned value = type_variable(s->solver, name);
        unsigned bind = type_pattern_binding(s->solver, name, value);
        type_require_subtype(s->solver, subject, bind, name);
        FlowBinding *entry = &bindings->values[bindings->count++];
        *entry = (FlowBinding){.name = name, .type = value, .previous = bindings->scope};
        bindings->scope = entry;
        return;
    }
    if (pattern->kind != CALL && pattern->kind != IDENT)
        unsupported(pattern->token, "this match pattern in principal inference");
    TypeTermId fields[MAX_ARGS];
    unsigned count = 0;
    for (Node *child = pattern->a; child; child = child->next) {
        if (count == MAX_ARGS) error(child->token, "too many variant fields");
        if (child->kind == IDENT && is(child->token, "_")) fields[count++] = UINT32_MAX;
        else {
            unsigned field = type_variable(s->solver, child->token);
            fields[count++] = field;
            principal_pattern(s, scope, bindings, child, field, true, depth + 1);
        }
    }
    unsigned shape = type_variant_shape(s->solver, pattern->token, scope->function->module, fields, count);
    type_require_subtype(s->solver, subject, shape, pattern->token);
}

static void principal_pattern_arm(Inference *s, const PrincipalScope *scope, PatternScope *first,
                                  Node *arm, TypeTermId subject, unsigned depth) {
    first->scope = scope->locals;
    principal_pattern(s, scope, first, arm->b, subject, false, depth + 1);
    for (Node *p = arm->b->next; p; p = p->next) {
        PatternScope other = {.scope = scope->locals};
        principal_pattern(s, scope, &other, p, subject, false, depth + 1);
        if (first->count != other.count) error(p->token, "shared patterns must bind the same names");
        for (unsigned j = 0; j < first->count; ++j) {
            Token *name = first->values[j].name;
            const FlowBinding *match = local_binding(other.scope, name);
            if (!match) error(name, "shared patterns must bind the same names");
            type_require_subtype(s->solver, first->values[j].type, match->type, name);
            type_require_subtype(s->solver, match->type, first->values[j].type, name);
        }
    }
    if (arm->c) {
        PrincipalScope branch = *scope;
        branch.locals = first->scope;
        unsigned guard = expression_type(s, &branch, arm->c, depth + 1);
        type_require_subtype(s->solver, guard, type_atom(s->solver, BOOL | TAINT, arm->c->token), arm->c->token);
    }
}

static unsigned principal_pattern_match(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    unsigned subject = expression_type(s, scope, n->a, depth + 1);
    unsigned count = 0;
    for (Node *arm = n->b; arm; arm = arm->next) ++count;
    TypeTermId *arms = allocate(count * sizeof(*arms));
    unsigned index = 0;
    for (Node *arm = n->b; arm; arm = arm->next) {
        PatternScope first = {0};
        principal_pattern_arm(s, scope, &first, arm, subject, depth);
        PrincipalScope branch = *scope;
        branch.locals = first.scope;
        arms[index++] = expression_type(s, &branch, arm->a, depth + 1);
    }
    return type_match_join(s->solver, arms, count, scope->function->module, n->token);
}

static Record *aggregate_target(const PrincipalScope *scope, Node *call, int *variant) {
    Node *ref = call->a;
    if (ref->kind != IDENT || scope_parameter(scope->function, ref->token) >= 0 ||
        local_binding(scope->locals, ref->token)) return NULL;
    Module *module = scope->function->module;
    Token *name = ref->token;
    *variant = -1;
    if (call->kind == METHOD) {
        if (!is(call->token, ".") || ref->type || type_name(name->text) || global_atomic(module, name)) return NULL;
        for (Import *it = module->imports; it; it = it->next) {
            if (!it->qualified || !is(name, it->alias->text)) continue;
            if (it->standard || !it->module) return NULL;
            name = call->name;
            Record *r = find_record(it->module, name);
            if (!r) r = find_variant(it->module, name, variant);
            if (!r || private_name(r->name) || (*variant >= 0 && private_name(r->fields[*variant].name))) return NULL;
            return r;
        }
        return NULL;
    }
    Type spelling = ref->type ? ref->type : type_name(name->text);
    if (spelling) return record(spelling);
    Record *r = find_record(module, name);
    if (!r) r = find_variant(module, name, variant);
    if (r || resolve(module, name)) return r;
    for (Import *it = module->imports; it; it = it->next) {
        if (it->qualified || !is(it->alias, name->text)) continue;
        if (it->standard) return NULL;
        if (!it->module) continue;
        r = find_variant(it->module, name, variant);
        if (r || resolve_public(it->module, name)) return r;
    }
    return NULL;
}

static bool principal_application(Type type, unsigned count, bool *typed, bool *sized, unsigned *budget);
static bool generic_variable(Type type, unsigned count);
static TypeTermId generic_layout(TypeSolver *s, Type pattern, const TypeTermId *formals, Token *site);
static TypeTermId generic_application(Inference *s, Type pattern, const TypeTermId *formals,
                                      Module *module, Token *site, unsigned depth);
static TypeTermId generic_component(Inference *s, Type type, Module *scope, Token *site, unsigned depth,
                                      const TypeTermId *formals);

static unsigned principal_aggregate(Inference *s, const PrincipalScope *scope, Node *call,
                                    Record *result, int variant, unsigned depth) {
    const RecordApplication *bound = !generic_record(result) && result->application && result->application->open ?
        result->application : NULL;
    if (bound) {
        // The explicit application carries the enclosing function's own
        // symbolic type and dimension arguments. Resolve the model's field
        // constraints against those arguments, rather than infer a second
        // unrelated application from the initializer values.
        bool typed[MAX_ARGS] = {0}, sized[MAX_ARGS] = {0};
        unsigned budget = PRINCIPAL_DEPTH * 2;
        if (variant >= 0 || !scope->formals || !scope->function->scheme ||
            !principal_application(result->type, scope->function->scheme->count, typed, sized, &budget))
            unsupported(call->token, "this explicit aggregate application in principal inference");
        for (unsigned j = 0; j < scope->function->scheme->count; ++j) {
            bool dimension = (scope->dimensions & (UINT64_C(1) << j)) != 0;
            if ((typed[j] && dimension) || (sized[j] && !dimension))
                unsupported(call->token, "this explicit aggregate argument kind in principal inference");
        }
        result = bound->model;
    }
    Record *shape = variant < 0 ? result : record(result->fields[variant].type);
    bool generic = generic_record(result);
    if (!shape || (!generic && result->application && result->application->open) ||
        result->constructor || result->capability || result->view_of || result->pool || result->links ||
        (result->tag_type && variant < 0) || shape->count > MAX_ARGS)
        unsupported(call->token, "this aggregate constructor in principal inference");
    // An inherited default aggregate has the complete inherited field
    // sequence in its nominal shape. A custom base initializer is a
    // separate call with a prefix and defaults; it is not an ordinary
    // field initializer and still requires its own inference rule.
    if (shape->base && base_constructor(shape, call->token))
        unsupported(call->token, "this base constructor in principal inference");
    // Invariants are checked at the actual construction boundary by the
    // ordinary predicate verifier. Carry the possible typed reason in
    // the algebraic row without claiming a runtime check for proof-only
    // clauses or a check the range analysis can discharge.
    for (Record *at = shape; at; at = at->base)
        for (Node *clause = at->invariants; clause; clause = clause->next)
            if (!clause->mode) type_reason_defer(s->solver, scope->effects, 1u << P_INVARIANT);
    TypeTermId formals[MAX_ARGS];
    for (unsigned j = 0; j < MAX_ARGS; ++j) formals[j] = UINT32_MAX;
    Type pattern = UNKNOWN;
    unsigned formal_count = 0;
    uint64_t field_formals[MAX_ARGS] = {0};
    const Scheme *scheme = NULL;
    if (generic) {
        scheme = model_scheme(result);
        if (!scheme || scheme->count > MAX_ARGS)
            unsupported(call->token, "this generic aggregate constructor in principal inference");
        formal_count = scheme->count;
        pattern = receiver_pattern(result);
        if (bound) {
            if (bound->count != formal_count) fatal("invalid explicit aggregate application");
            for (unsigned j = 0; j < formal_count; ++j) {
                Type arg = bound->arguments[j];
                formals[j] = arg & SIZE_ARGUMENT ? type_size(s->solver, arg & ~SIZE_ARGUMENT, call->token) :
                    generic_component(s, arg, scope->function->module, call->token, depth + 1, scope->formals);
            }
        }
        bool typed[MAX_ARGS] = {0}, sized[MAX_ARGS] = {0};
        unsigned budget = PRINCIPAL_DEPTH * 2;
        if (!principal_application(pattern, formal_count, typed, sized, &budget))
            unsupported(call->token, "this generic aggregate constructor in principal inference");
        for (int at = 0; at < shape->count; ++at) {
            const Field *field = &shape->fields[at];
            Type type = field->type;
            bool used[MAX_ARGS] = {0}, dimension[MAX_ARGS] = {0};
            unsigned field_budget = PRINCIPAL_DEPTH * 2;
            if (open_type(type)) {
                if (generic_variable(type, formal_count)) used[variable_index(type)] = true;
                else if (!principal_application(type, formal_count, used, dimension, &field_budget))
                    unsupported(call->token, "this compound generic constructor field in principal inference");
            }
            if (field->shape & SHAPE_VARIABLE) dimension[field->shape & ~SHAPE_VARIABLE] = true;
            for (unsigned j = 0; j < formal_count; ++j) {
                if (!used[j] && !dimension[j]) continue;
                field_formals[at] |= UINT64_C(1) << j;
            }
        }
    }
    bool provided[MAX_ARGS] = {0};
    struct { TypeTermId value; unsigned formal; Token *site; } pending[MAX_ARGS];
    unsigned pending_count = 0, count = 0;
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->mode || arg->a->kind == SPREAD)
            unsupported(arg->token, "these constructor arguments in principal inference");
        int at = arg->name ? lookup_field(shape, arg->name) : (int)count;
        if (at < 0 || at >= shape->count) error(arg->token, "unknown or excess field in constructor");
        if (provided[at]) error(arg->token, "duplicate field argument");
        provided[at] = true;
        ++count;
        const Field *field = &shape->fields[at];
        if (field->name && private_name(field->name) && field->scope != scope->function->module)
            error(arg->token, "cannot construct a record with a private field");
        unsigned actual = expression_type(s, scope, arg->a, depth + 1);
        if (field->shape) {
            if (!list_depth(field->type) && !string(field->type))
                unsupported(arg->token, "this fixed field in principal inference");
            uint64_t mask = field_formals[at];
            while (mask) {
                unsigned j = (unsigned)__builtin_ctzll(mask);
                mask &= mask - 1;
                if (formals[j] == UINT32_MAX) formals[j] = type_variable(s->solver, arg->token);
            }
            TypeTermId expected = generic && open_type(field->type) ?
                generic_layout(s->solver, field->type, formals, arg->token) :
                concrete_shape(s, field->type, scope->function->module, arg->token, depth + 1);
            bool variable = field->shape & SHAPE_VARIABLE;
            TypeTermId dimension = variable ? formals[field->shape & ~SHAPE_VARIABLE] :
                type_size(s->solver, field->shape, arg->token);
            if (string(field->type)) {
                expected = type_fixed_text(s->solver, field->type, dimension, arg->token);
                if (!variable) expected = type_fixed_guard(s->solver, expected, scope->effects, arg->token);
                type_require_subtype(s->solver, actual, expected, arg->token);
                continue;
            }
            // Concrete byte-array fields accept byte strings as fixed
            // initializers, padded to the field capacity. Use the same
            // guarded conversion as fixed local arrays, not list subtyping.
            if (!variable && !open_type(field->type) && unqualified(element(field->type)) == U8 &&
                arg->a->kind != ARRAY) {
                const TypeTerm *source = type_term(s->solver, actual);
                if (byte_string(source->atom) || byte_string(type_single_atom(s->solver, actual))) {
                    expected = type_fixed_record_list(s->solver, expected, dimension, arg->token);
                    TypeTermId guard = type_fixed_initializer(s->solver, expected, scope->effects, arg->token);
                    type_require_subtype(s->solver, actual, guard, arg->token);
                    continue;
                }
            }
            if (arg->a->kind == ARRAY && arg->a->a) {
                uint32_t length = 0;
                for (Node *item = arg->a->a; item; item = item->next) ++length;
                actual = type_fixed_record_list(s->solver, actual, type_size(s->solver, length, arg->token), arg->token);
                expected = type_fixed_record_list(s->solver, expected, dimension, arg->token);
            } else if (variable) expected = type_fixed_record_list(s->solver, expected, dimension, arg->token);
            else type_effect_add(s->solver, scope->effects, 0, true);
            type_require_subtype(s->solver, actual, expected, arg->token);
            continue;
        }
        if (generic && open_type(field->type)) {
            Type type = field->type;
            if (generic_variable(type, formal_count) && !list_depth(type)) {
                unsigned index = variable_index(type);
                if (bound) {
                    type_require_store(s->solver, actual, formals[index], arg->token);
                    continue;
                }
                const TypeTerm *term = type_term(s->solver, actual);
                if (term->kind == LITERAL_SHAPE) {
                    // A contextual literal must not choose the representation
                    // before the other fields or enclosing context do.
                    pending[pending_count].value = actual;
                    pending[pending_count].formal = index;
                    pending[pending_count++].site = arg->token;
                    continue;
                }
                if (formals[index] != UINT32_MAX)
                    type_require_same(s->solver, actual, formals[index], arg->token);
                else formals[index] = actual;
            } else {
                bool variable = generic_variable(type, formal_count);
                uint64_t mask = field_formals[at];
                while (mask) {
                    unsigned j = (unsigned)__builtin_ctzll(mask);
                    mask &= mask - 1;
                    if (formals[j] == UINT32_MAX) formals[j] = type_variable(s->solver, arg->token);
                }
                TypeTermId expected = variable ? generic_layout(s->solver, type, formals, arg->token) :
                    generic_application(s, type, formals, scope->function->module, arg->token, depth + 1);
                // The application/list relation constrains type arguments
                // invariantly. Do not infer a fresh unrelated field layout.
                type_require_subtype(s->solver, actual, expected, arg->token);
            }
        } else {
            unsigned expected = concrete_shape(s, field->type, scope->function->module, arg->token, depth + 1);
            type_require_subtype(s->solver, actual, expected, arg->token);
        }
    }
    for (int j = 0; j < shape->count && count != (unsigned)shape->count; ++j)
        if (!provided[j] && shape->fields[j].initial) {
            provided[j] = true;
            ++count;
        }
    if (count != (unsigned)shape->count) error(call->token, "missing field in constructor");
    if (generic) {
        // When no nonliteral field determines a type argument, infer the
        // same default numeric representation as delayed source literals.
        Type hints[MAX_ARGS] = {0};
        for (unsigned j = 0; j < pending_count; ++j) {
            unsigned index = pending[j].formal;
            if (formals[index] != UINT32_MAX) continue;
            const Node *literal = type_term(s->solver, pending[j].value)->literal;
            if (literal->kind == UNARY) literal = literal->a;
            if (literal->token->kind == REAL) hints[index] = F64;
        }
        for (unsigned j = 0; j < pending_count; ++j) {
            unsigned index = pending[j].formal;
            if (formals[index] != UINT32_MAX || hints[index] == F64) continue;
            Type atom = type_term(s->solver, pending[j].value)->atom;
            hints[index] = type_concrete_join(hints[index], atom, pending[j].site);
        }
        for (unsigned j = 0; j < pending_count; ++j) {
            unsigned index = pending[j].formal;
            if (formals[index] == UINT32_MAX) {
                formals[index] = result->tag_type ? type_union_argument(s->solver, pending[j].site) :
                    type_variable(s->solver, pending[j].site);
                type_default_atom(s->solver, formals[index], hints[index]);
            }
            // This is a field initializer into an already chosen storage
            // representation. A literal can fit it but cannot widen it.
            type_require_store(s->solver, pending[j].value, formals[index], pending[j].site);
        }
        bool partial = false;
        for (unsigned j = 0; j < formal_count; ++j)
            if (formals[j] == UINT32_MAX) {
                if (!result->tag_type) unsupported(call->token, "this unbound generic constructor argument in principal inference");
                formals[j] = type_union_argument(s->solver, call->token);
                partial = true;
            }
        TypeTermId application = generic_application(s, pattern, formals, scope->function->module, call->token, depth + 1);
        if (partial) type_partial_application(s->solver, application);
        return application;
    }
    return concrete_shape(s, result->type, scope->function->module, call->token, depth + 1);
}

static bool dictionary_items(Node *source, Node *extra) {
    return extra && source->kind == METHOD && !source->b && is(source->name, "items") && is(source->token, ".");
}

static unsigned principal_element(Inference *s, const PrincipalScope *scope, Node *source, Node *extra,
                                   unsigned depth) {
    if (dictionary_items(source, extra)) {
        if (extra->next) error(source->name, "dictionary items() requires a key and a value binding");
        TypeTermId receiver = expression_type(s, scope, source->a, depth + 1);
        TypeTermId pair = type_variable(s->solver, source->name);
        TypeTermId required = type_table_items(s->solver, pair, source->name);
        type_require_subtype(s->solver, receiver, required, source->name);
        return pair;
    }
    unsigned iterable = expression_type(s, scope, source, depth + 1);
    unsigned item = type_variable(s->solver, source->token);
    unsigned required = type_iterable_shape(s->solver, item, scope->effects, false, source->token);
    type_require_subtype(s->solver, iterable, required, source->token);
    return item;
}

static const FlowBinding *principal_iteration_bindings(Inference *s, const PrincipalScope *scope,
                                                       unsigned item, Token *first, Node *extra, bool write_value, bool copy_values,
                                                       TypeTermId iteration_source) {
    TypeTermId types[MAX_ARGS];
    Token *names[MAX_ARGS] = {first};
    unsigned count = 1;
    for (Node *part = extra; part; part = part->next) {
        if (count == MAX_ARGS) error(part->token, "too many iteration bindings");
        names[count++] = part->token;
    }
    types[0] = item;
    if (count > 1) {
        for (unsigned j = 0; j < count; ++j) types[j] = type_variable(s->solver, names[j]);
        TypeTermId pattern = type_tuple_shape(s->solver, types, count, first);
        type_require_subtype(s->solver, item, pattern, first);
    }
    const FlowBinding *locals = scope->locals;
    for (unsigned j = 0; j < count; ++j) {
        Token *name = names[j];
        if (is(name, "_")) continue;
        if (scope_parameter(scope->function, name) >= 0 || local_binding(locals, name))
            unsupported(name, "this iteration binding in principal inference");
        FlowBinding *binding = allocate(sizeof(*binding));
        bool table_value = write_value && j == 1;
        bool writable = (table_value || copy_values || iteration_source) && !constant_name(name);
        *binding = (FlowBinding){.name = name, .type = types[j], .previous = locals,
                                 .writable = writable, .table_value = table_value,
                                 .iteration_source = iteration_source};
        locals = binding;
    }
    return locals;
}

static unsigned principal_generator(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth,
                                    bool allow_chain) {
    PrincipalScope body = *scope;
    body.effects = type_effect_row(s->solver, n->token);
    body.early_return = NULL;
    Node *clause = n;
    for (;;) {
        if (depth >= PRINCIPAL_DEPTH) error(clause->token, "principal inference nesting limit reached");
        unsigned item = principal_element(s, &body, clause->b, clause->d, depth);
        body.locals = principal_iteration_bindings(s, &body, item, clause->name, clause->d, false, false, 0);
        if (clause->c) {
            unsigned filter = expression_type(s, &body, clause->c, depth + 1);
            type_require_subtype(s->solver, filter, type_boolean(), clause->c->token);
        }
        if (clause->a->kind != FOR_CLAUSE) break;
        if (n->kind != COMPREHENSION && !allow_chain)
            unsupported(clause->a->token, "more than one for clause outside a comprehension, sum or consuming loop");
        clause = clause->a;
        ++depth;
    }
    Node *expression = clause->a;
    unsigned output;
    if (n->kind == COMPREHENSION && n->mode != BUILD_LIST) {
        Node *entry = expression;
        unsigned key = expression_type(s, &body, entry->a, depth + 1);
        bool dictionary = entry->b != NULL;
        unsigned value = dictionary ? expression_type(s, &body, entry->b, depth + 1) : 0;
        output = type_table_shape(s->solver, key, value, dictionary, n->mode >= BUILD_FLAT_DICT, n->token);
    } else {
        output = expression_type(s, &body, expression, depth + 1);
    }
    if (n->kind == GENERATOR) return type_iterable_shape(s->solver, output, body.effects, true, n->token);
    type_effect_include(s->solver, body.effects, scope->effects, n->token);
    type_effect_add(s->solver, scope->effects, 0, true);
    if (n->kind == QUANTIFIER) {
        type_require_subtype(s->solver, output, type_boolean(), expression->token);
        return type_boolean();
    }
    return n->mode == BUILD_LIST ? type_list_shape(s->solver, output, n->token) : output;
}

static unsigned principal_table(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    bool dictionary = n->mode == BUILD_DICT || n->mode == BUILD_FLAT_DICT;
    bool flat = n->mode >= BUILD_FLAT_DICT;
    Type type = n->type;
    TypeTermId declared = 0, key, item = 0;
    if (type && open_table(type) && scope->formals) {
        declared = generic_application(s, type, scope->formals, scope->function->module, n->token, depth + 1);
        const TypeTerm *layout = type_term(s->solver, declared);
        if (layout->kind != TABLE_SHAPE || layout->dictionary != dictionary || layout->flat != flat)
            unsupported(n->token, "this declared generic table layout in principal inference");
        key = type_arguments_of(layout)[0];
        item = layout->result;
    } else {
        if (type && (!table_type(type) || open_type(type) || ((table_item(type) != UNKNOWN) != dictionary)))
            unsupported(n->token, "this declared table layout in principal inference");
        key = type ? type_atom(s->solver, table_key(type), n->token) : type_variable(s->solver, n->token);
        if (dictionary) item = type ? type_atom(s->solver, table_item(type), n->token) : type_variable(s->solver, n->token);
    }
    for (Node *entry = n->a; entry; entry = entry->next) {
        unsigned actual_key = expression_type(s, scope, entry->a, depth + 1);
        type_require_subtype(s->solver, actual_key, key, entry->a->token);
        if (dictionary) {
            unsigned actual_item = expression_type(s, scope, entry->b, depth + 1);
            type_require_subtype(s->solver, actual_item, item, entry->b->token);
        }
    }
    if (n->a) type_effect_add(s->solver, scope->effects, 0, true);
    return declared ? declared : type ? type_atom(s->solver, type, n->token) :
                  type_table_shape(s->solver, key, item, dictionary, flat, n->token);
}

static unsigned tuple_item(Inference *s, Module *module, unsigned tuple, unsigned position, Token *site) {
    Token *key = allocate(sizeof(*key));
    *key = *site;
    key->text = format("%u", position);
    key->length = (uint32_t)strlen(key->text);
    key->kind = NUMBER;
    unsigned element = type_variable(s->solver, site);
    unsigned field = type_field(s->solver, key, module, element, false);
    type_require_subtype(s->solver, tuple, field, site);
    return element;
}

static const FlowBinding *outcome_binding(const PrincipalScope *scope, const FlowBinding *locals,
                                          Token *name, unsigned type) {
    if (scope_parameter(scope->function, name) >= 0 || local_binding(locals, name))
        unsupported(name, "this outcome binding in principal inference");
    FlowBinding *binding = allocate(sizeof(*binding));
    *binding = (FlowBinding){.name = name, .type = type, .previous = locals};
    return binding;
}

typedef struct {
    TypeTermId success;
    EffectRowId effects;
    OutcomeRow patterns;
    unsigned named;
} OutcomeSubject;

static const FlowBinding *outcome_bindings(Inference *s, const PrincipalScope *scope,
                                            Node *arm, const OutcomeSubject *subject) {
    const FlowBinding *locals = scope->locals;
    TypeTermId success = subject->success;
    if (arm->b) {
        unsigned index = 0;
        for (Node *field = arm->b->a; field; field = field->next, ++index) {
            Token *name = field->token;
            if (is(name, "_")) continue;
            unsigned part = tuple_item(s, scope->function->module, success, index, name);
            locals = outcome_binding(scope, locals, name, part);
        }
    }
    if (arm->name && !is(arm->name, "_")) {
        bool family = !arm->type && (arm->mode == ERROR || arm->mode == PANIC);
        unsigned payload = arm->mode == OK ? success : (arm->type >= 256) ?
            concrete_shape(s, arm->type, scope->function->module, arm->name, 0) : family ?
            type_payload_binding(s->solver, subject->effects, (unsigned)arm->mode, subject->named,
                                 subject->patterns, arm->name) :
            type_atom(s->solver, STR, arm->name);
        locals = outcome_binding(scope, locals, arm->name, payload);
    }
    return locals;
}

static OutcomeSubject outcome_subject(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    PrincipalScope subject = *scope;
    subject.effects = type_effect_row(s->solver, n->token);
    unsigned success = expression_type(s, &subject, n->a, depth + 1);
    unsigned handled = 0, named = 0;
    bool wildcard = false;
    size_t count = 0;
    for (Node *arm = n->b; arm; arm = arm->next) {
        wildcard |= arm->mode == OTHERWISE;
        if (arm->type >= 256) ++count;
        else if (arm->type) named |= 1u << arm->type;
        else handled |= family_mask(arm->mode);
    }
    handled |= named;
    OutcomeAlternative *items = count ? allocate(count * sizeof(*items)) : NULL;
    size_t at = 0;
    for (Node *arm = n->b; arm; arm = arm->next)
        if ((arm->type >= 256)) items[at++] = (OutcomeAlternative){.family = (unsigned)arm->mode, .payload = arm->type};
    OutcomeRow payloads = {items, count};
    // A catch-all dispatches success and errors only. Absence and panic still need explicit arms.
    if (wildcard) {
        type_reason_limit(s->solver, subject.effects, ERROR_MASK | handled, n->token);
        type_payload_patterns(s->solver, subject.effects, payloads);
        handled |= ERROR_MASK;
    }
    if (count) type_handle_payloads(s->solver, subject.effects, scope->effects, handled, payloads, n->token);
    else type_handle_reasons(s->solver, subject.effects, scope->effects, handled, n->token);
    return (OutcomeSubject){success, subject.effects, payloads, named};
}

static const PrincipalMethod *principal_method(const Inference *s, unsigned receiver, Token *name) {
    for (const PrincipalMethod *m = s->methods; m; m = m->next)
        if (m->receiver == receiver && is(name, m->signature->name->text)) return m;
    return NULL;
}

/* Dynamic interface calls are bound to the interface declaration's
 * labels and defaults rather than those of the selected implementation.
 * The same lexical argument mapper used for direct calls applies to
 * the contract, then the method constraint handles dispatch. */
static Function *principal_interface_method(Type receiver, Token *name) {
    Record *r=record(receiver);
    if (!r || !r->view_of || !r->view_of->interface || r->view_of->interface->kind==CALLABLE) return NULL;
    for (TypeMember *member=r->view_of->interface->members; member; member=member->next)
        if (member->method && is(name,member->signature->name->text)) return member->signature;
    return NULL;
}

static TypeTermId principal_interface_arrow(Inference *s, Function *f, Token *site, unsigned depth) {
    if (!f->result || f->scheme || f->count > MAX_ARGS)
        unsupported(site,"this dynamic interface signature in principal inference");
    TypeTermId params[MAX_ARGS];
    for (int j=0;j<f->count;++j)
        params[j]=concrete_shape(s,f->params[j].type,f->module,site,depth+1);
    TypeTermId result=concrete_shape(s,f->result,f->module,site,depth+1);
    return type_function(s->solver,params,(unsigned)f->count,result,type_effect_row(s->solver,site),site);
}

static TypeTermId principal_atomic_method(Inference *s, const PrincipalScope *scope, Node *n,
                                           Type type, bool indirect, unsigned depth) {
    if (scope->contract) error(n->name, "an atomic operation needs an executable body");
    if (indirect != is(n->token, "->"))
        error(n->name, indirect ? "use '->' on an atomic pointer" : "use '.' on an atomic cell");
    AtomicAction action = atomic_action(n->name, type);
    unsigned arity = atomic_arity(action);
    Node *arg = n->b;
    TypeTermId target = type_atom(s->solver, type, n->name);
    for (unsigned j = 0; j < arity; ++j, arg = arg->next) {
        if (!arg || arg->name) error(n->name, "'%s' expects %u positional values", n->name->text, arity);
        if (arg->mode || arg->a->kind == SPREAD)
            unsupported(arg->token, "this atomic argument in principal inference");
        TypeTermId value = expression_type(s, scope, arg->a, depth + 1);
        type_require_subtype(s->solver, value, target, arg->token);
    }
    (void)atomic_order(arg, action);
    type_effect_add(s->solver, scope->effects, 1u << EFFECT_ATOMIC, false);
    if (atomic_can_overflow(action, type))
        type_reason_add(s->solver, scope->effects, 1u << P_OVERFLOW);
    return type_atom(s->solver, atomic_result(action, type), n->name);
}

static bool principal_capture_visible(void *context, Token *name) {
    const PrincipalScope *scope = context;
    if (local_binding(scope->locals, name) || scope_parameter(scope->function, name) >= 0) return true;
    uint64_t dimensions = scope->dimensions;
    while (dimensions) {
        unsigned j = (unsigned)__builtin_ctzll(dimensions);
        dimensions &= dimensions - 1;
        if (is(name, scope->function->scheme->formals[j].name->text)) return true;
    }
    return false;
}

/* A function value can be called in another context than the one naming it. */
static PrincipalScope value_scope(const Inference *s, const PrincipalScope *scope) {
    PrincipalScope anywhere = *scope;
    anywhere.in_context = !s->program->contexts;
    return anywhere;
}

static unsigned principal_lambda(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (scope->contract) error(n->token, "contract requires a pure expression");
    PrincipalScope anywhere = value_scope(s, scope);
    Function *original = lambda_function(scope->function->module, n->token);
    TypeTermId captures[MAX_ARGS];
    if (original->captures_resolved) {
        for (int j = 0; j < original->captures; ++j) {
            Param *parameter = &original->params[original->count - original->captures + j];
            Node read = {.kind = IDENT, .token = parameter->name};
            TypeTermId value = expression_type(s, scope, &read, depth + 1);
            if (parameter->reference) {
                int at = scope_parameter(scope->function, parameter->name);
                if (at >= 0 && scope->function->params[at].reference)
                    value = scope->parameters[at];
                else value = type_address_operation(s->solver, value, false, scope->function->module, parameter->name);
            }
            captures[j] = value;
        }
        return remember_callable(s, infer_function(s, original, scope->handler_context_known ? scope : &anywhere, depth + 1, captures, NULL),
                                 original, captures, NULL, scope->contextual, scope->function == s->root && !scope->contextual);
    }
    Token *names[MAX_ARGS];
    int count = lambda_capture_names(original, principal_capture_visible, (void *)scope, names);
    if (!count) return remember_callable(s, infer_function(s, original, scope->handler_context_known ? scope : &anywhere, depth + 1, NULL, NULL),
                                        original, NULL, NULL, scope->contextual, scope->function == s->root && !scope->contextual);
    Function *f = allocate(sizeof(*f));
    *f = *original;
    int visible = f->count;
    f->params = allocate((size_t)(visible + count) * sizeof(*f->params));
    if (visible) memcpy(f->params, original->params, (size_t)visible * sizeof(*f->params));
    bool writable[MAX_ARGS];
    for (int j = 0; j < count; ++j) {
        Token *name = names[j];
        Node read = {.kind = IDENT, .token = name};
        const FlowBinding *local = local_binding(scope->locals, name);
        int at = scope_parameter(scope->function, name);
        if (!local && at >= 0 && scope->function->params[at].reference) {
            captures[j] = type_variable(s->solver, name);
            TypeTermId access = type_deref_shape(s->solver, captures[j], false, name);
            type_require_subtype(s->solver, scope->parameters[at], access, name);
        } else captures[j] = expression_type(s, scope, &read, depth + 1);
        if (lambda_capture_written(original, name, true))
            type_require_capture_write(s->solver, captures[j], name);
        writable[j] = local ? local->writable : at >= 0 && !constant_name(name);
        f->params[visible + j] = (Param){.name = name, .captured = true};
    }
    if (f->scheme) {
        Scheme *scheme = allocate(sizeof(*scheme));
        *scheme = *f->scheme;
        scheme->parameters = allocate((size_t)(visible + count) * sizeof(*scheme->parameters));
        if (visible) memcpy(scheme->parameters, f->scheme->parameters, (size_t)visible * sizeof(*scheme->parameters));
        f->scheme = scheme;
    }
    f->count += count;
    f->captures = count;
    f->captures_resolved = true;
    return remember_callable(s, infer_function(s, f, scope->handler_context_known ? scope : &anywhere, depth + 1, captures, writable), f, captures, writable, scope->contextual, scope->function == s->root && !scope->contextual);
}

static void add_application_argument(TypeTermId *arguments, TypeCallArgument *metadata,
                                     unsigned *count, TypeTermId value, Token *name, Token *site,
                                     bool spread) {
    if (*count == MAX_ARGS) error(site, "too many callable application arguments");
    unsigned j = (*count)++;
    arguments[j] = value;
    metadata[j] = (TypeCallArgument){.name = name, .site = site, .named_spread = spread && name};
}

// A called untyped parameter is a requirement on its possible lexical
// origins. Preserve the original labels and tuple-spread override semantics
// until each origin's fresh formal signature is instantiated by the solver.
static unsigned application_arguments(Inference *s, const PrincipalScope *scope, Node *call,
                                      TypeTermId *args, TypeCallArgument *metadata, unsigned depth) {
    unsigned count = 0;
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->mode) unsupported(arg->token, "these argument qualifiers in principal inference");
        Node *value = arg->a;
        if (value->kind != SPREAD) {
            add_application_argument(args, metadata, &count, expression_type(s, scope, value, depth + 1),
                                     arg->name, arg->token, false);
            continue;
        }
        if (arg->name) unsupported(arg->token, "a named spread in principal inference");
        if (value->a->kind == TUPLE) {
            for (Node *item = value->a->a; item; item = item->next)
                add_application_argument(args, metadata, &count,
                                         expression_type(s, scope, item->a, depth + 1),
                                         item->name, item->token, true);
            continue;
        }
        TypeTermId spread = expression_type(s, scope, value->a, depth + 1);
        TypeTermId fields[MAX_ARGS];
        Token *names[MAX_ARGS];
        unsigned items;
        if (project_tuple_spread(s, spread, arg->token, fields, names, &items)) {
            for (unsigned j = 0; j < items; ++j)
                add_application_argument(args, metadata, &count, fields[j], names[j], arg->token, true);
        } else {
            add_application_argument(args, metadata, &count, spread, NULL, arg->token, false);
            metadata[count - 1].spread = true;
        }
    }
    return count;
}

// Fixed-arity positional builtins accept the same tuple spreads as
// ordinary calls, but no list spread or labels. If one tuple has not
// been solved yet, the remaining arity determines its structural bound.
static void builtin_positional_terms(Inference *s, const PrincipalScope *scope, Node *call,
                                     TypeTermId *terms, unsigned arity, unsigned depth, const char *diagnostic) {
    unsigned direct = 0;
    bool spread = false;
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->name || arg->mode) error(call->token, "%s", diagnostic);
        spread |= arg->a->kind == SPREAD;
        ++direct;
    }
    if (!spread) {
        if (direct != arity) error(call->token, "%s", diagnostic);
        unsigned j = 0;
        for (Node *arg = call->b; arg; arg = arg->next)
            terms[j++] = expression_type(s, scope, arg->a, depth + 1);
        return;
    }
    TypeTermId args[MAX_ARGS];
    TypeCallArgument metadata[MAX_ARGS];
    unsigned count = application_arguments(s, scope, call, args, metadata, depth);
    unsigned unresolved = 0, known = 0;
    for (unsigned j = 0; j < count; ++j) {
        if (metadata[j].name) error(call->token, "%s", diagnostic);
        if (metadata[j].spread) ++unresolved;
        else ++known;
    }
    if (known > arity || (!unresolved && known != arity)) error(call->token, "%s", diagnostic);
    if (unresolved > 1) unsupported(call->token, "several unresolved tuple spreads in a positional builtin");
    unsigned out = 0;
    for (unsigned j = 0; j < count; ++j) {
        if (!metadata[j].spread) {
            terms[out++] = args[j];
            continue;
        }
        unsigned remaining = arity - known;
        Token *site = metadata[j].site;
        for (unsigned k = 0; k < remaining; ++k) terms[out + k] = type_variable(s->solver, site);
        TypeTermId tuple = type_positional_spread_shape(s->solver, terms + out, remaining, site);
        type_require_subtype(s->solver, args[j], tuple, site);
        out += remaining;
    }
}

static bool deferred_named_spread(const PrincipalScope *scope, const Function *f, Node *call,
                                  const PrincipalCallable *closure) {
    if (f->captures && !closure) return false;
    for (const PrincipalScope *p = scope; p; p = p->parent)
        if (p->function == f) return false;
    for (int j = 0; j < f->count; ++j)
        if (f->params[j].atomic || f->params[j].shape) return false;
    bool spread = false, position_known = true, named = false;
    unsigned position = 0;
    for (Node *arg = call->b; arg; arg = arg->next) {
        if (arg->mode) return false;
        if (arg->name) named = true;
        if (arg->a->kind != SPREAD) {
            if (!arg->name && position < MAX_ARGS) ++position;
            continue;
        }
        Node *source = arg->a->a;
        if (source->kind == TUPLE) {
            for (Node *item = source->a; item; item = item->next) {
                if (item->name) named = true;
                else if (position < MAX_ARGS) ++position;
            }
            continue;
        }
        // Literal arrays in an already reached typed rest position have
        // known argument count, including zero. Expand them directly
        // rather than introducing an unconstrained empty-list element.
        if (source->kind == ARRAY && position_known && !named && f->rest &&
            f->params[f->rest - 1].rest == TYPED_REST && position >= (unsigned)(f->rest - 1)) {
            for (Node *item = source->a; item && position < MAX_ARGS; item = item->next) ++position;
            continue;
        }
        spread = true;
        position_known = false;
    }
    return spread;
}

static TypeTermId principal_bare_result(Inference *s, const PrincipalScope *scope, Token *site) {
    uint64_t missing = named_output_missing(scope->assigned_outputs, scope->all_outputs);
    if (missing) {
        unsigned j = (unsigned)__builtin_ctzll(missing);
        Function *f = scope->function;
        Record *tuple = record(f->result);
        Token *name = f->result_names ? f->result_names[j] : tuple->fields[j].name;
        error(site, "named result '%s' may be uninitialized", name->text);
    }
    if (scope->constructor_result) return scope->constructor_result;
    return scope->all_outputs ? scope->output_result : type_atom(s->solver, VOID, site);
}

static TypeTermId principal_return_value(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (!n->a) return principal_bare_result(s, scope, n->token);
    TypeTermId actual = expression_type(s, scope, n->a, depth);
    if (scope->constructor_result) {
        // A constructor returns its receiver on ordinary completion; an
        // explicit return expression may only end in a failure.
        type_require_subtype(s->solver, actual, type_atom(s->solver, NEVER, n->token), n->token);
        return actual;
    }
    if (!scope->all_outputs || type_single_atom(s->solver, actual) == NEVER) return actual;
    Record *tuple = record(scope->function->result);
    TypeTermId fields[MAX_ARGS];
    Token *names[MAX_ARGS];
    for (int j = 0; j < tuple->count; ++j) {
        fields[j] = concrete_shape(s, tuple->fields[j].type, scope->function->module, n->token, depth + 1);
        names[j] = tuple->fields[j].name;
    }
    TypeTermId target = type_output_tuple_shape(s->solver, fields, names, (unsigned)tuple->count, n->token);
    type_require_subtype(s->solver, actual, target, n->token);
    return scope->output_result;
}

static bool unit_target_not_local(const PrincipalScope *scope, Node *target, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH || !target) return false;
    if (target->kind == FIELD && target->a->kind == IDENT) target = target->a;
    if (target->kind == IDENT)
        return !local_binding(scope->locals, target->token) && scope_parameter(scope->function, target->token) < 0;
    return target->kind == BINARY && unit_target_not_local(scope, target->a, depth + 1) &&
           unit_target_not_local(scope, target->b, depth + 1);
}

static TypeTermId principal_address(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (scope->contract) error(n->token, "taking a safe pointer requires an executable body");
    TypeSolver *solver = s->solver;
    Module *module = scope->function->module;
    Token *site = n->token, *fields[PRINCIPAL_DEPTH];
    Node *base = n->a;
    unsigned count = 0;
    while (base->kind == FIELD) {
        if (count == PRINCIPAL_DEPTH) error(site, "pointer field path too deep");
        fields[count++] = base->name;
        base = base->a;
    }
    TypeTermId value, pointer = 0;
    bool indexed = base->kind == INDEX, read_only = false;
    if (base->kind == DEREFERENCE) {
        pointer = expression_type(s, scope, base->a, depth + 1);
        value = type_variable(solver, site);
        TypeTermId deref = type_deref_shape(solver, value, false, site);
        type_require_subtype(solver, pointer, deref, site);
    } else {
        Node *owner = indexed ? base->a : base;
        Token *owner_fields[PRINCIPAL_DEPTH];
        unsigned owner_count = 0;
        while (owner->kind == FIELD) {
            if (owner_count == PRINCIPAL_DEPTH) error(site, "pointer field path too deep");
            owner_fields[owner_count++] = owner->name;
            owner = owner->a;
        }
        if (owner->kind != IDENT) error(site, "a safe pointer requires a stable variable or field");
        const FlowBinding *local = local_binding(scope->locals, owner->token);
        int at = scope_parameter(scope->function, owner->token);
        if (local) {
            if (local->atomic) error(site, "an atomic address requires an atomic pointer parameter");
            if (local->output && !(scope->assigned_outputs & named_output_bit(local->output - 1)))
                error(owner->token, "named result '%s' may be uninitialized", owner->token->text);
            if (local->output || local->table_value || (local->fixed && !indexed))
                error(site, "cannot take a stable address of '%s'", owner->token->text);
            read_only = !local->writable || constant_name(local->name);
            value = local->type;
        } else if (at >= 0) {
            const Param *param = &scope->function->params[at];
            if (scope->in_default || param->reference || param->captured)
                unsupported(site, "this parameter borrow in principal inference");
            if (param->atomic) error(site, "an atomic address requires an atomic pointer parameter");
            if (param->shape && !indexed) error(site, "cannot take a stable address of '%s'", owner->token->text);
            Function *f = scope->function;
            bool ordinary_receiver = instance_method(f) && !f->member &&
                                     !linear(f->receiver->type) && !f->receiver->view_of;
            read_only = constant_name(param->name) || (!at && instance_method(f) &&
                         !updates_receiver(f) && !ordinary_receiver);
            value = scope->parameters[at];
        } else {
            // An unqualified field in an ordinary method denotes the
            // same stable receiver place as this.field. It is not a
            // global or dynamically resolved storage location.
            Field *field = ordinary_receiver_field(scope->function,owner->token);
            if (!field || scope->in_default) unsupported(site,"this nonlocal borrow in principal inference");
            if (field->shape && !indexed) error(site,"cannot take a stable address of '%s'",owner->token->text);
            read_only = constant_name(field->name);
            value = type_variable(solver,site);
            TypeTermId access = type_field(solver,field->name,module,value,false);
            type_require_subtype(solver,scope->parameters[0],access,site);
        }
        while (owner_count) {
            Token *name = owner_fields[--owner_count];
            TypeTermId result = type_variable(solver, name);
            type_require_subtype(solver, value, type_field(solver, name, module, result, false), name);
            value = result;
        }
        if (indexed) {
            if (base->b->next) error(site, "a borrowed element requires exactly one index");
            TypeTermId index = expression_type(s, scope, base->b, depth + 1);
            TypeTermId item = type_variable(solver, site);
            type_require_subtype(solver, value, type_borrow_index(solver, index, item, scope->effects, site), site);
            type_effect_add(solver, scope->effects, 0, true);
            value = item;
        }
    }
    while (count) {
        Token *name = fields[--count];
        TypeTermId result = type_variable(solver, name);
        type_require_subtype(solver, value, type_field(solver, name, module, result, false), name);
        value = result;
    }
    return type_project_address(solver, value, pointer, indexed, read_only, module, site);
}

static const Binding *principal_io_binding(Inference *s,const PrincipalScope *scope) {
    if (!s->concrete || scope->contextual || !scope->context) return NULL;
    const Binding *binding=context_principal_binding(scope->context,IO_SLOT);
    return binding && binding->source ? binding : NULL;
}

/* In a concrete lexical context the provider's own arrow supplies its
 * success and effect/outcome constraints. The concrete context checker
 * continues to validate provider restrictions and argument execution. */
static TypeTermId principal_io_provider_call(Inference *s,const PrincipalScope *scope,const Binding *binding,
                                             Node *call,Token *name,unsigned depth) {
    Function *provider=resolve_public(binding->source,name);
    if (!provider) error(binding->slot,"io provider requires %s",name->text);
    if (provider==scope->function) error(name,"io provider calls its own slot");
    TypeTermId callee=named_type(s,scope,provider,name,depth+1), args[MAX_ARGS];
    unsigned count=named_arguments(s,scope,provider,callee,call,args,depth+1,NULL);
    const TypeTerm *arrow=type_term(s->solver,callee);
    if (arrow->kind != FUNCTION_SHAPE || arrow->count != count) unsupported(name,"this io provider signature in principal inference");
    TypeTermId result=arrow->result;
    EffectRowId effects=arrow->effects;
    const TypeTermId *params=type_arguments_of(arrow);
    for (unsigned j=0;j<count;++j) type_require_subtype(s->solver,args[j],params[j],name);
    type_effect_include(s->solver,effects,scope->effects,name);
    return result;
}

static bool principal_database_call(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth,
                                    TypeTermId *result) {
    if (n->kind != METHOD || plain_call(scope->function, scope->locals, n)) return false;
    Node *first = n->b;
    PrincipalDatabaseCall call = {.effects = scope->effects, .name = n->name, .site = n->token,
                                  .module = scope->function->module};
    if (is(n->name, "transaction")) {
        Node *body = NULL;
        bool serializable = false;
        for (Node *arg = first; arg; arg = arg->next) {
            if (arg->name && is(arg->name, "body") && !body && arg->a->kind == TRANSACTION_BODY)
                body = arg->a;
            else if (arg->name && is(arg->name, "isolation") && !serializable &&
                     arg->a->kind == IDENT && is(arg->a->token, "serializable")) serializable = true;
            else return false;
        }
        if (!body || !serializable) return false;
        call.kind = PRINCIPAL_DB_TRANSACTION;
        // The transaction body has its own lexical scope and no implicit
        // captures. Its parameter receives the receiver's transaction
        // capability when the receiver constraint is solved.
        Function *f = &((TransactionBody *)body)->function;
        call.body = infer_function(s, f, NULL, depth + 1, NULL, NULL);
    } else if (is(n->name,"only") && first && !first->name && !first->mode && !first->next &&
               first->a->kind == FIELD && first->a->a->kind == IDENT && is(first->a->a->token,"Db") &&
               is(first->a->name,"get")) {
        call.kind=PRINCIPAL_DB_ONLY;
    } else if (is(n->name,"restrict") && first && !first->next && first->name && is(first->name,"get") &&
               !first->mode && first->a->kind == IDENT && !local_binding(scope->locals,first->a->token) &&
               scope_parameter(scope->function,first->a->token) < 0) {
        Function *policy=resolve(scope->function->module,first->a->token);
        if (!policy || policy->count != 1 || policy->params[0].type != I32 || policy->params[0].copy || policy->contracts)
            return false;
        call.kind=PRINCIPAL_DB_RESTRICT;
        call.body=infer_function(s,policy,NULL,depth+1,NULL,NULL);
        const TypeTerm *arrow=type_term(s->solver,call.body);
        type_require_subtype(s->solver,arrow->result,type_boolean(),n->name);
        type_effect_limit(s->solver,arrow->effects,0,n->name);
        type_reason_limit(s->solver,arrow->effects,0,n->name);
    } else if (is(n->name, "get") && first && first->a->kind == IDENT && !first->name && !first->mode &&
               first->next && !first->next->next && !first->next->name && !first->next->mode &&
               scope_parameter(scope->function, first->a->token) < 0 && !local_binding(scope->locals, first->a->token)) {
        Record *row = find_record(call.module, first->a->token);
        if (!row) return false;
        call.kind = PRINCIPAL_DB_GET;
        call.row = row->type;
        call.arguments[0] = expression_type(s, scope, first->next->a, depth + 1);
    } else if (is(n->name, "put") && first && first->a->kind == LITERAL && first->a->token->kind == STRING &&
               first->next && first->next->next && !first->next->next->next &&
               !first->name && !first->mode && !first->next->name && !first->next->mode &&
               !first->next->next->name && !first->next->next->mode) {
        call.kind = PRINCIPAL_DB_PUT;
        unsigned j = 0;
        for (Node *arg = first; arg; arg = arg->next)
            call.arguments[j++] = expression_type(s, scope, arg->a, depth + 1);
    } else return false;
    TypeTermId receiver = expression_type(s, scope, n->a, depth + 1);
    call.read_only = !principal_writable_root(scope, n->a);
    call.result = type_variable(s->solver, n->token);
    call.requirement = type_database_operation(s->solver, receiver, call.result, n->name);
    PrincipalDatabaseCall *entry = allocate(sizeof(*entry));
    *entry = call;
    entry->next = s->database_calls;
    s->database_calls = entry;
    *result = call.result;
    return true;
}

static unsigned principal_split_sum(Inference *s, const PrincipalScope *scope, TypeTermId list,
                                    Node *options, Token *site, unsigned depth) {
    TypeTermId split = 0;
    bool has_split = false, reassociate = false;
    for (Node *arg = options; arg; arg = arg->next) {
        Node *option = arg->a, *factor = NULL;
        if (arg->name) error(arg->name, "sum accepts split(n) and reassociate");
        if (option->kind == IDENT && is(option->token, "reassociate")) {
            if (reassociate) error(arg->token, "duplicate reassociate");
            reassociate = true;
            continue;
        }
        if (arg->mode) factor = option;
        else if (option->kind == CALL && option->a->kind == IDENT && is(option->a->token, "split") &&
                 option->b && !option->b->name && !option->b->next) factor = option->b->a;
        if (!factor) error(arg->token, "sum accepts split(n) and reassociate");
        if (has_split) error(arg->token, "duplicate split directive");
        PrincipalScope compile = *scope;
        compile.effects = type_effect_row(s->solver, factor->token);
        split = expression_type(s, &compile, factor, depth + 1);
        has_split = true;
    }
    if (reassociate && !has_split) error(site, "reassociate requires split(n)");
    return type_list_sum_operation(s->solver, list, split, has_split, reassociate,
                                   scope->effects, scope->function->module, site);
}

static Token *principal_thread_member(const PrincipalScope *scope, Node *n) {
    if (principal_namespace(scope, n, "thread", true)) return n->name;
    if (n->kind != CALL || n->a->kind != IDENT) return NULL;
    Token *name = n->a->token;
    if (is(name, "join") && builtin_named(scope->function, scope->locals, n, "join")) return name;
    if (!(is(name, "start") || is(name, "join") || is(name, "available")) ||
        !principal_standard_call(scope, n, "thread", name->text)) return NULL;
    for (Import *import = scope->function->module->imports; import; import = import->next)
        if (!import->qualified && import->standard && is(import->standard, "thread") &&
            is(import->alias, name->text)) return name;
    return NULL;
}

/* A direct address of a global atomic has static storage. Preserve that
 * fact for the worker's nominal handle; an incoming atomic pointer or a
 * stack-local address is not assumed to be global. */
static bool principal_global_worker_atomics(const PrincipalScope *scope, Function *worker, Node *args) {
    if (!worker || worker->captures || worker->count > MAX_ARGS) return false;
    bool found[MAX_ARGS] = {0}, any = false;
    PrincipalArguments position = {0};
    for (Node *arg = args; arg; arg = arg->next) {
        if (arg->mode || arg->a->kind == SPREAD) return false;
        int index = argument_position(worker, &position, arg->name, arg->token);
        if (index < 0 || index >= worker->count) return false;
        if (!worker->params[index].atomic) continue;
        Node *address = arg->a;
        if (address->kind != ADDRESS_OF || !address->name || local_binding(scope->locals, address->name) ||
            scope_parameter(scope->function, address->name) >= 0 ||
            !global_atomic(scope->function->module, address->name)) return false;
        any = found[index] = true;
    }
    for (int j = 0; j < worker->count; ++j)
        if (worker->params[j].atomic && !found[j]) return false;
    return any;
}

static unsigned principal_thread_start(Inference *s, const PrincipalScope *scope, Node *n, Token *site, unsigned depth) {
    Node *first = n->b;
    if (!first || first->name || first->a->kind != IDENT)
        error(site, "thread.start requires a named worker function");
    Node worker = {.kind = CALL, .token = site, .a = first->a};
    Node **tail = &worker.b;
    Node *arg = first->next;
    for (; arg; arg = arg->next) {
        if (arg->name && (is(arg->name, "name") || is(arg->name, "stack") || is(arg->name, "core"))) break;
        *tail = allocate(sizeof(Node));
        **tail = *arg;
        tail = &(*tail)->next;
    }
    *tail = NULL;
    // Thread and task launches share the worker-call constraint graph:
    // arguments are evaluated here, the worker's outcome row stays
    // detached until join; nominal worker specialization is retained.
    Node launch = {.kind = SPAWN, .mode = true, .token = site, .a = &worker};
    TypeTermId launched = expression_type(s, scope, &launch, depth + 1);
    const TypeTerm *shape = type_term(s->solver, launched);
    if (shape->kind != TASK_SHAPE) error(site, "expected a worker function or a lambda binding");
    EffectRowId outcomes = shape->effects;
    unsigned options = 0;
    for (Node *option = arg; option; option = option->next) {
        Token *name = option->name;
        if (!name || (!is(name, "name") && !is(name, "stack") && !is(name, "core")))
            error(option->token, "worker arguments must precede thread options");
        unsigned index = is(name, "name") ? 0 : is(name, "stack") ? 1 : 2;
        if (options & (1u << index)) error(name, "thread option '%s' supplied twice", name->text);
        options |= 1u << index;
        Type type = !index ? STR : I32;
        if (index == 1 && option->a->kind == LITERAL && quantity(option->a->type))
            type = byte_size_type(s->program, name);
        TypeTermId value = expression_type(s, scope, option->a, depth + 1);
        type_require_storage(s->solver, value, type_atom(s->solver, type, name), name, STORE_CONVERTIBLE);
    }
    type_effect_add(s->solver, scope->effects, 1u << EFFECT_THREAD, false);
    type_effect_open(s->solver, scope->effects, 0);
    type_reason_defer(s->solver, scope->effects, (1u << E_MEMORY) | (1u << E_DENIED) |
                      ((options & 1) ? (1u << E_LONG) | (1u << E_ENCODING) : 0));
    type_handle_reasons(s->solver, outcomes, scope->effects, PANIC_MASK | ERROR_MASK | ABSENT_MASK, site);
    if (scope->statement == n && scope->in_threads) {
        type_route_reasons(s->solver, outcomes, scope->threads, PANIC_MASK, ROUTE_ABANDON, site);
        type_reason_leave(s->solver, scope->threads, (1u << E_PANICKED) | (1u << E_MEMORY));
    }
    return type_thread_from_task(s->solver, launched, site,
        principal_global_worker_atomics(scope, type_term(s->solver, launched)->thread_worker, worker.b));
}

/* Only the launch itself can fail here. The task reports its own failures, and
 * those of tasks it leaves behind, to its await or to its scheduler. */
static TypeTermId principal_task(Inference *s, const PrincipalScope *scope, Node *spawn,
                                 TypeTermId result, EffectRowId worker) {
    EffectRowId task = type_effect_row(s->solver, spawn->token);
    type_route_reasons(s->solver, worker, task, 0, ROUTE_REPORT, spawn->token);
    bool abandoned = scope->statement == spawn;
    // What abandons a handle in its scheduler's own function ends the
    // scheduler too, and only a panic can take the place of that failure.
    unsigned lost = !abandoned && scope->in_scheduler ? ERROR_MASK | ABSENT_MASK : 0;
    type_route_reasons(s->solver, task, scope->effects, lost, abandoned ? ROUTE_ABANDON : ROUTE_HOLD, spawn->token);
    type_effect_open(s->solver, scope->effects, 0);
    type_reason_defer(s->solver, scope->effects, (1u << E_MEMORY) | (1u << E_DENIED));
    return type_task_shape(s->solver, result, task, spawn->token);
}

static Type principal_list_item(Inference *s, const PrincipalScope *scope, Node *n) {
    Record *queue = s->program->continuation_queue, *r = scope->function->handler_owner;
    if (!queue || !r || n->kind != IDENT || local_binding(scope->locals, n->token)) return UNKNOWN;
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].type == queue->type && is(n->token, r->fields[j].name->text)) return r->state_lists[j];
    return UNKNOWN;
}

static bool principal_queue(Inference *s, const PrincipalScope *scope, Node *n) {
    return principal_list_item(s, scope, n) != UNKNOWN;
}

static bool principal_continuation(Inference *s, const PrincipalScope *scope, Node *n) {
    Record *cont = s->program->continuation;
    if (cont && n->kind == METHOD && is(n->name, "pop") && principal_list_item(s, scope, n->a) == cont->type) return true;
    if (!cont || n->kind != IDENT) return false;
    const FlowBinding *local = local_binding(scope->locals, n->token);
    if (local) return type_single_atom(s->solver, local->type) == cont->type;
    if (scope_parameter(scope->function, n->token) >= 0) {
        Function *f = scope->function;
        return f->params[scope_parameter(f, n->token)].type == cont->type;
    }
    Record *r = scope->function->handler_owner;
    for (int j = 0; r && j < r->count; ++j)
        if (r->fields[j].type == cont->type && is(n->token, r->fields[j].name->text)) return true;
    return false;
}

static unsigned expression_type(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) error(n->token, "principal inference nesting limit reached");
    switch (n->kind) {
    case IDENT: {
        if (scope->contract == P_POST && is(n->token, "result")) return scope->post_result;
        if (scope->dimensions && scope->function->scheme) {
            uint64_t mask = scope->dimensions;
            while (mask) {
                unsigned j = (unsigned)__builtin_ctzll(mask);
                mask &= mask - 1;
                if (is(n->token, scope->function->scheme->formals[j].name->text))
                    return type_atom(s->solver, I32, n->token);
            }
        }
        const FlowBinding *local = local_binding(scope->locals, n->token);
        if (local) {
            if (local->output && !(scope->assigned_outputs & (named_output_bit(local->output - 1))))
                error(n->token, "named result '%s' may be uninitialized", n->token->text);
            if (local->atomic) error(n->token, "use an atomic operation to access this binding");
            if (local->fuel) error(n->token, "a work allowance can only be used with apply (budget = ...)");
            return local->type;
        }
        int at = scope_parameter(scope->function, n->token);
        if (at >= 0) {
            int visible = scope->function->count - scope->function->captures;
            if (scope->in_default && at >= scope->default_before && at < visible)
                error(n->token, "a default cannot use a later parameter");
            if (scope->in_default && at >= visible && scope->function->params[at].reference) {
                TypeTermId value = type_variable(s->solver, n->token);
                TypeTermId access = type_deref_shape(s->solver, value, false, n->token);
                type_require_subtype(s->solver, scope->parameters[at], access, n->token);
                return value;
            }
            if (scope->function->params[at].atomic)
                error(n->token, "use an atomic operation to access this binding");
            return scope->parameters[at];
        }
        Record *receiver = scope->function->receiver;
        if (receiver && !is_constructor(scope->function) && scope->function->count) {
            for (int j = 0; j < receiver->count; ++j) {
                Field *field = &receiver->fields[j];
                if (!is(n->token, field->name->text)) continue;
                unsigned result = type_variable(s->solver, n->token);
                unsigned access = type_field(s->solver, field->name, scope->function->module, result, false);
                type_require_subtype(s->solver, scope->parameters[0], access, n->token);
                return result;
            }
        }
        if (global_atomic(scope->function->module, n->token))
            error(n->token, "use an atomic operation to access this binding");
        if (principal_continuation(s, scope, n)) return type_atom(s->solver, s->program->continuation->type, n->token);
        Function *f = resolve(scope->function->module, n->token);
        if (!f || operator_function(f))
            error(n->token, "unknown parameter or local-module function in principal inference");
        for (int j = 0; j < f->count; ++j)
            if (f->params[j].atomic) unsupported(n->token, "an atomic borrower as a first-class callable");
        PrincipalScope anywhere = value_scope(s, scope);
        return remember_callable(s, named_type(s, scope->handler_context_known ? scope : &anywhere, f, n->token, depth), f, NULL, NULL, scope->contextual, scope->function == s->root && !scope->contextual);
    }
    case LITERAL:
        if (is(n->token, "true") || is(n->token, "false")) return type_boolean();
        if (is(n->token, "none")) {
            type_reason_add(s->solver, scope->effects, ABSENT_MASK);
            return type_atom(s->solver, NEVER, n->token);
        }
        if (n->token->kind == STRING || n->token->kind == CHARACTER ||
            ((n->token->kind == NUMBER || n->token->kind == REAL) && (!n->name || quantity(n->type))))
            return type_literal(s->solver, n);
        unsupported(n->token, "this literal in principal inference");
    case DESTRUCT: {
        Node operand = {.kind = IDENT, .token = n->name};
        Type type = type_single_atom(s->solver, expression_type(s, scope, &operand, depth + 1));
        Record *r = record(type);
        if (!r) unsupported(n->name, "an unresolved destruct operand in principal inference");
        bool allowed = false;
        for (Destroyer *d = r->destroyers; d; d = d->next)
            if (d->function == scope->function) allowed = true;
        if (!allowed) error(n->name, "destruct is only allowed in a listed destroyer of this type");
        if (!r->count) return type_atom(s->solver, VOID, n->name);
        if (r->count == 1) return concrete_shape(s, r->fields[0].type, scope->function->module, n->name, depth + 1);
        if (r->count > MAX_ARGS) unsupported(n->name, "this destruct result in principal inference");
        TypeTermId fields[MAX_ARGS];
        for (int j = 0; j < r->count; ++j)
            fields[j] = concrete_shape(s, r->fields[j].type, scope->function->module, n->name, depth + 1);
        return type_tuple_shape(s->solver, fields, r->count, n->name);
    }
    case LAMBDA: return principal_lambda(s, scope, n, depth);
    case INTERPOLATE: {
        unsigned result = type_variable(s->solver, n->token);
        bool empty = true;
        for (Node *part = n->a; part; part = part->next) {
            unsigned output;
            if (part->token->kind == PART || part->token->kind == TAIL) {
                if (!part->token->length) continue;
                output = type_literal(s->solver, part);
            } else {
                unsigned value = expression_type(s, scope, part, depth + 1);
                output = type_format_operation(s->solver, value, UNKNOWN, scope->function->module, part->token);
            }
            empty = false;
            type_require_subtype(s->solver, output, result, part->token);
        }
        if (empty) return type_atom(s->solver, ASCII, n->token);
        type_effect_open(s->solver, scope->effects, TEXT_FAILURES);
        return result;
    }
    case NEW_NODE: {
        if (scope->contract || scope->in_default) error(n->token, "new requires an executable body");
        Record *node = find_record(scope->function->module, n->name);
        if (!node || !node->links) error(n->name, "expected a struct with reciprocal links");
        if (private_name(node->name) && node->module != scope->function->module)
            error(n->token, "private node type");
        if (node->count > MAX_ARGS)
            unsupported(n->token, "this node allocation in principal inference");
        value_slots(node->type);
        if (n->b) {
            Node *path = n->b;
            Node *root = path->kind == FIELD ? path->a : path;
            bool indirect = root->kind == DEREFERENCE;
            if (!indirect && root->kind != IDENT) error(root->token, "expected a named pool or pool field");
            if (!indirect && !principal_writable_root(scope, root))
                error(root->token, "cannot modify an immutable pool owner");
            TypeTermId owner = expression_type(s, scope, indirect ? root->a : root, depth + 1);
            type_require_pool_anchor(s->solver, owner, node->type, path->kind == FIELD ? path->name : NULL,
                                     indirect, scope->function->module, path->token);
        }
        bool supplied[MAX_ARGS] = {0};
        int position = 0;
        for (Node *arg = n->a; arg; arg = arg->next, ++position) {
            if (arg->a->kind == SPREAD) unsupported(arg->token, "spreading into a linked node");
            int index = arg->name ? lookup_field(node, arg->name) : position;
            if (index < 0) error(arg->token, "unknown node field");
            if (index >= node->count) error(arg->token, "too many node initializers");
            if (supplied[index]) error(arg->token, "duplicate node initializer");
            supplied[index] = true;
            Field field = node->fields[index];
            if (private_name(field.name) && field.scope != scope->function->module)
                error(arg->token, "private node field");
            if (field.shape) unsupported(arg->token, "this fixed node field in principal inference");
            TypeTermId expected = concrete_shape(s, field.type, field.scope, arg->token, depth + 1);
            if ((field.type & OPTIONAL_POINTER) && arg->a->kind == LITERAL && is(arg->a->token, "none"))
                continue; // the nullable pointer value, not an absent result
            TypeTermId actual = expression_type(s, scope, arg->a, depth + 1);
            type_require_subtype(s->solver, actual, expected, arg->token);
        }
        for (int j = 0; j < node->count; ++j)
            if (!supplied[j] && !node->fields[j].inverse)
                error(n->token, "missing initializer for '%s'", node->fields[j].name->text);
        type_effect_add(s->solver, scope->effects, 1u << EFFECT_ALLOC, false);
        type_reason_add(s->solver, scope->effects, 1u << E_MEMORY);
        // The concrete region/loan checker establishes node lifetime,
        // reciprocal-link consistency and the allocation owner.
        return type_atom(s->solver, POINTER_TYPE | node->type, n->token);
    }
    case COMPTIME: {
        // Type the expression through the same algebraic constraints, but
        // do not attach its evaluation effects to the runtime body. The
        // deterministic constant evaluator subsequently proves the value
        // and rejects any operation or failure that cannot be folded.
        PrincipalScope evaluation = *scope;
        evaluation.effects = type_effect_row(s->solver, n->token);
        evaluation.early_return = NULL;
        return expression_type(s, &evaluation, n->a, depth + 1);
    }
    case MEASURE: {
        TypeTermId operand;
        Type type = n->type;
        if (type) {
            if (type == VOID) error(n->token, "void has no value layout");
            if (record(type) && record(type)->capability)
                error(n->token, "opaque capability has no public layout");
            if (scope->formals && generic_variable(type, scope->function->scheme->count))
                operand = generic_layout(s->solver, type, scope->formals, n->token);
            else if (scope->formals && open_type(type))
                operand = generic_application(s, type, scope->formals, scope->function->module, n->token, depth);
            else if (principal_atom(type))
                operand = concrete_shape(s, type, scope->function->module, n->token, depth + 1);
            else unsupported(n->token, "this measured type in principal inference");
        } else {
            PrincipalScope unevaluated = *scope;
            unevaluated.effects = type_effect_row(s->solver, n->token);
            unevaluated.early_return = NULL;
            operand = expression_type(s, &unevaluated, n->a, depth + 1);
        }
        type_require_layout(s->solver, operand, n->token);
        return type_atom(s->solver, U64, n->token);
    }
    case CAST: {
        if (scope->formals && generic_variable(n->type, scope->function->scheme->count) && !list_depth(n->type)) {
            unsigned source = expression_type(s, scope, n->a, depth + 1);
            unsigned target = generic_layout(s->solver, n->type, scope->formals, n->token);
            unsigned cast = type_dependent_cast_operation(s->solver, source, target, scope->function->module, n->token);
            type_operator_lowered(s->solver, scope->effects);
            return cast;
        }
        if (!principal_atom(n->type) || (n->type & LIST) || (record(n->type) && !record(n->type)->refinement && !quantity(n->type)))
            unsupported(n->token, "this explicit cast in principal inference");
        unsigned source = expression_type(s, scope, n->a, depth + 1);
        unsigned cast = type_cast_operation(s->solver, source, n->type, scope->function->module, n->token);
        type_operator_lowered(s->solver, scope->effects);
        return cast;
    }
    case UNARY: {
        if (n->mode == NEG && literal(n) && (!n->a->name || quantity(n->a->type))) return type_literal(s->solver, n);
        unsigned operand = expression_type(s, scope, n->a, depth + 1);
        return symbolic_operation(s, scope, n->mode, operand, 0, false, n->token);
    }
    case BINARY: {
        // A syntactically flat left-associative expression can contain
        // dozens of operands without nesting scopes. Traverse the left
        // spine iteratively, in exactly the original operand and operator
        // order; right-subexpression and callable nesting remain bounded.
        // No arithmetic reassociation or failure reordering is performed.
        Node *inline_spine[16], **spine = inline_spine;
        size_t count = 0;
        Node *first = n;
        while (first->kind == BINARY) {
            if (++count > MAX_SLOTS) error(n->token, "principal binary expression limit reached");
            first = first->a;
        }
        if (count > sizeof(inline_spine) / sizeof(*inline_spine))
            spine = allocate(count * sizeof(*spine));
        Node *part = n;
        for (size_t j = 0; j < count; ++j) {
            spine[j] = part;
            part = part->a;
        }
        unsigned left = expression_type(s, scope, first, depth + 1);
        while (count) {
            part = spine[--count];
            unsigned right = expression_type(s, scope, part->b, depth + 1);
            if (is(part->token, "&&") || is(part->token, "||"))
                left = type_predicate_join(s->solver, left, right, scope->function->module, part->token);
            else left = symbolic_operation(s, scope, part->mode, left, right, true, part->token);
        }
        return left;
    }
    case CHAIN: {
        Node *other = n->b->a;
        bool left_none = n->a->kind == LITERAL && is(n->a->token, "none");
        bool right_none = other->kind == LITERAL && is(other->token, "none");
        if (!n->b->next && (n->b->mode == EQ || n->b->mode == NE) && left_none != right_none &&
            principal_continuation(s, scope, left_none ? other : n->a))
            return type_boolean();
        if (!n->b->next && (n->b->mode == EQ || n->b->mode == NE) && left_none != right_none) {
            unsigned pointer = expression_type(s, scope, left_none ? other : n->a, depth + 1);
            type_require_link_pointer(s->solver, pointer, false, n->token);
            return type_boolean();
        }
        unsigned left = expression_type(s, scope, n->a, depth + 1);
        if (n->b->mode == CONTAINS) {
            if (n->b->a->kind == RANGE) {
                if (n->b->next) error(n->b->next->token, "a range membership test cannot be chained");
                Node *range = n->b->a;
                TypeTermId low = expression_type(s, scope, range->a, depth + 1);
                TypeTermId high = expression_type(s, scope, range->b, depth + 1);
                TypeTermId above = symbolic_operation(s, scope, LE, low, left, true, n->b->token);
                TypeTermId below = symbolic_operation(s, scope, LE, left, high, true, n->b->token);
                return type_predicate_join(s->solver, above, below, scope->function->module, n->b->token);
            }
            unsigned right = expression_type(s, scope, n->b->a, depth + 1);
            unsigned result = type_variable(s->solver, n->token);
            type_require_subtype(s->solver, result, type_atom(s->solver, BOOL | TAINT, n->token), n->token);
            unsigned access = type_index_shape_many(s->solver, &left, 1, result, false, true,
                                                    scope->effects, scope->function->module, n->token);
            type_require_subtype(s->solver, right, access, n->token);
            type_effect_open(s->solver, scope->effects, 0);
            return result;
        }
        bool first = true;
        TypeTermId result = type_boolean();
        for (Node *part = n->b; part; part = part->next) {
            unsigned right = expression_type(s, scope, part->a, depth + 1);
            unsigned comparison = symbolic_operation(s, scope, part->mode, left, right, true, part->token);
            result = first ? comparison : type_predicate_join(s->solver, result, comparison,
                                                               scope->function->module, part->token);
            first = false;
            left = right;
        }
        return result;
    }
    case TUPLE: {
        TypeTermId fields[MAX_ARGS];
        Token *names[MAX_ARGS];
        unsigned count = 0;
        for (Node *item = n->a; item; item = item->next) {
            if (count == MAX_ARGS) error(item->token, "too many tuple fields");
            names[count] = item->name;
            fields[count++] = expression_type(s, scope, item->a, depth + 1);
        }
        return type_named_tuple_shape(s->solver, fields, names, count, n->token);
    }
    case GENERATOR: case COMPREHENSION: case QUANTIFIER:
        return principal_generator(s, scope, n, depth, n->kind == GENERATOR);
    case RANGE: {
        unsigned left = expression_type(s, scope, n->a, depth + 1);
        unsigned right = expression_type(s, scope, n->b, depth + 1);
        unsigned item = type_range_operation(s->solver, left, right, scope->function->module, n->token);
        EffectRowId effects = type_effect_row(s->solver, n->token);
        return type_iterable_shape(s->solver, item, effects, true, n->token);
    }
    case ARRAY: {
        unsigned item = type_variable(s->solver, n->token);
        bool spread = false;
        for (Node *value = n->a; value; value = value->next) {
            spread |= value->kind == SPREAD;
            unsigned actual = expression_type(s, scope, value, depth + 1);
            type_require_subtype(s->solver, actual, item, value->token);
        }
        // Evaluating each element already contributes its own effect
        // row. Ordinary list storage contributes only allocation
        // failure, not an unknown nominal outcome. A spread may invoke
        // a still-unresolved generator or iteration operation.
        if (n->a) type_effect_open(s->solver, scope->effects,
                                  spread ? ~0u : (1u << E_MEMORY));
        return type_list_shape(s->solver, item, n->token);
    }
    case TABLE_LITERAL:
        return principal_table(s, scope, n, depth);
    case SLICE: {
        unsigned receiver = expression_type(s, scope, n->a, depth + 1);
        Node *parts[] = {n->b, n->c};
        TypeTermId bounds[2] = {0};
        for (unsigned j = 0; j < 2; ++j) {
            Node *part = parts[j];
            if (!part) continue;
            bounds[j] = expression_type(s, scope, part, depth + 1);
            if (literal(part)) {
                Literal bound = parse_literal(part, UNKNOWN, UNKNOWN);
                if (integer(bound.type) && !bound.bits) {
                    if (part->kind == UNARY) error(part->token, "negative zero is not a valid index");
                }
            }
        }
        unsigned result = type_variable(s->solver, n->token);
        unsigned access = type_slice_shape(s->solver, n, bounds, result);
        type_require_subtype(s->solver, receiver, access, n->token);
        type_effect_add(s->solver, scope->effects, 0, true);
        return result;
    }
    case INDEX: {
        if (principal_queue(s, scope, n->a) && n->b && !n->b->next) {
            TypeTermId at = expression_type(s, scope, n->b, depth + 1);
            type_require_storage(s->solver, at, type_atom(s->solver, I64, n->token), n->token, STORE_CONVERTIBLE);
            return type_atom(s->solver, principal_list_item(s, scope, n->a), n->token);
        }
        unsigned receiver = expression_type(s, scope, n->a, depth + 1);
        TypeTermId indices[MAX_ARGS];
        unsigned count = 0;
        for (Node *index = n->b; index; index = index->next) {
            if (count == MAX_ARGS - 1) error(index->token, "too many indices");
            indices[count++] = expression_type(s, scope, index, depth + 1);
        }
        unsigned result = type_variable(s->solver, n->token);
        unsigned access = type_index_shape_many(s->solver, indices, count, result, false, false,
                                                scope->effects, scope->function->module, n->token);
        type_require_subtype(s->solver, receiver, access, n->token);
        // The receiver constraint determines the actual index effect.
        // Keep the row open until it is solved, without preemptively
        // introducing unknown nominal failures for builtin indexing.
        type_effect_open(s->solver, scope->effects, 0);
        return result;
    }
    case CPU_DISPATCH:
        // One lexical expression is checked on every selected profile.
        // Hardware facilities affect instruction selection, not its type.
        return expression_type(s, scope, n->b, depth + 1);
    case ISEL: case HOIST:
        // Requested encoding or placement does not alter the source type.
        // Concrete lowering still verifies applicability and safe motion.
        return expression_type(s, scope, n->a, depth + 1);
    case ADDRESS_OF:
        return principal_address(s, scope, n, depth);
    case DEREFERENCE: {
        unsigned pointer = expression_type(s, scope, n->a, depth + 1);
        unsigned value = type_variable(s->solver, n->token);
        unsigned access = type_deref_shape(s->solver, value, false, n->token);
        type_require_subtype(s->solver, pointer, access, n->token);
        type_effect_add(s->solver, scope->effects, 0, true);
        return value;
    }
    case FIELD: {
        Node *root = n;
        while (root->kind == FIELD) root = root->a;
        if (root->kind == IDENT && scope_parameter(scope->function, root->token) < 0 &&
            !local_binding(scope->locals, root->token)) {
            Type machine = machine_field_type(n);
            if (machine) return type_atom(s->solver, machine, n->token);
        }
        bool indirect = n->a->kind == DEREFERENCE;
        unsigned receiver = expression_type(s, scope, indirect ? n->a->a : n->a, depth + 1);
        unsigned result = type_variable(s->solver, n->token);
        TypeTermId field = indirect ? type_pointer_field(s->solver, n->name, scope->function->module, result, false) :
                                      type_member_read(s->solver, n->name, scope->function->module, result, scope->effects);
        type_require_subtype(s->solver, receiver, field, n->name);
        if (indirect) type_effect_add(s->solver, scope->effects, 0, true);
        return result;
    }
    case PERFORM: {
        if (scope->contract || scope->in_default) error(n->name, "a contract cannot perform an operation");
        TypeTermId args[MAX_ARGS];
        unsigned count = 0;
        for (Node *arg = n->b; arg; arg = arg->next) {
            if (arg->name || arg->a->kind == SPREAD) unsupported(arg->token, "this operation argument in principal inference");
            if (count == MAX_ARGS) error(arg->token, "too many operation arguments");
            args[count++] = expression_type(s, scope, arg->a, depth + 1);
        }
        Context *outer = NULL;
        Function *arm = scope->handler_context_known ?
                        context_principal_arm(s->program, scope->context, n->name, &outer) : NULL;
        type_effect_open(s->solver, scope->effects, arm ? 0 : ~0u);
        if (arm && arm->keeps) {
            if ((unsigned)arm->count != count + 1)
                error(n->name, "'%s' takes %d argument%s here", n->name->text, arm->count - 1, arm->count == 2 ? "" : "s");
            for (unsigned j = 0; j < count; ++j) {
                Type type = arm->params[j].type ? arm->params[j].type : I64;
                type_require_storage(s->solver, args[j], type_atom(s->solver, type, n->name), n->name, STORE_CONVERTIBLE);
            }
            return type_atom(s->solver, I32, n->name);
        }
        if (arm) {
            if ((unsigned)arm->count != count)
                error(n->name, "'%s' takes %d argument%s here", n->name->text, arm->count, arm->count == 1 ? "" : "s");
            PrincipalScope outside = {.parent = scope, .context = outer,
                                      .handler_context_known = true, .contextual = scope->contextual};
            TypeTermId callee = named_type(s, &outside, arm, n->name, depth + 1);
            TypeTerm arrow = *type_term(s->solver, callee);
            if (arrow.kind != FUNCTION_SHAPE || arrow.count != count)
                unsupported(n->name, "this handler signature in principal inference");
            for (unsigned j = 0; j < count; ++j)
                type_require_subtype(s->solver, args[j], type_arguments_of(&arrow)[j], n->name);
            if (arm->abortive) type_handle_reasons(s->solver, arrow.effects, scope->effects, ABSENT_MASK, n->name);
            else type_effect_include(s->solver, arrow.effects, scope->effects, n->name);
            return arm->drops ? type_atom(s->solver, NEVER, n->name) : arrow.result;
        }
        return type_variable(s->solver, n->name);
    }
    case AWAIT: {
        if (scope->contract || scope->in_default || !scope->early_return)
            error(n->token, "a task needs an executable body");
        TypeTermId task = expression_type(s, scope, n->a, depth + 1);
        TypeTermId result = type_variable(s->solver, n->token);
        TypeTermId expected = type_task_shape(s->solver, result, scope->effects, n->token);
        type_require_subtype(s->solver, task, expected, n->token);
        type_effect_open(s->solver, scope->effects, scope->in_context ? 0 : 1u << E_MEMORY);
        if (scope->in_context) type_reason_defer(s->solver, scope->effects, await_reasons(scope->context));
        return result;
    }
    case SPAWN: case METHOD: case CALL: {
        Node *spawn = n->kind == SPAWN ? n : NULL;
        if (spawn) {
            if (scope->contract || scope->in_default || !scope->early_return)
                error(n->token, "a task needs an executable body");
            n = spawn->a;
            if ((n->kind != CALL && n->kind != METHOD) || (!plain_call(scope->function, scope->locals, n) &&
                !(n->kind == CALL && n->a->kind == IDENT && local_binding(scope->locals, n->a->token))))
                error(spawn->token, "spawn requires a named function call or a lambda binding");
        }
        TypeTermId database_result;
        if (principal_database_call(s, scope, n, depth, &database_result)) return database_result;
        if (s->program->continuation_queue && !spawn && n->kind == METHOD && principal_queue(s, scope, n->a)) {
            for (Node *arg = n->b; arg; arg = arg->next) (void)expression_type(s, scope, arg->a, depth + 1);
            if (is(n->name, "len")) return type_atom(s->solver, I32, n->name);
            if (is(n->name, "pop")) return type_atom(s->solver, principal_list_item(s, scope, n->a), n->name);
            return type_atom(s->solver, VOID, n->name);
        }
        if (s->program->continuation && !spawn && n->kind == CALL && (n->a->kind == IDENT || n->a->kind == METHOD)) {
            if (principal_continuation(s, scope, n->a)) {
                if (n->b && (n->b->next || n->b->name || n->b->mode))
                    error(n->b->token, "a continuation is resumed with at most one value");
                if (n->b) expression_type(s, scope, n->b->a, depth + 1);
                type_effect_open(s->solver, scope->effects, ~0u);
                return type_atom(s->solver, I32, n->token);
            }
            bool held = n->b && n->b->a->kind == IDENT &&
                        (local_binding(scope->locals, n->b->a->token) || scope_parameter(scope->function, n->b->a->token) >= 0);
            Function *started = n->b && !held && (n->b->a->kind == IDENT || n->b->a->kind == FIELD) ? named_task(scope->function->module, n->b->a) : NULL;
            if (n->a->kind == IDENT && builtin_start(scope->function->module, n->a->token) && !local_binding(scope->locals, n->a->token) &&
                started && started->started) {
                int count = 0;
                for (Node *arg = n->b->next; arg; arg = arg->next, ++count) {
                    if (arg->name || arg->mode || count == started->count) error(arg->token, "start expects the function's arguments");
                    TypeTermId actual = expression_type(s, scope, arg->a, depth + 1);
                    if (started->params[count].type) {
                        TypeTermId expected = type_atom(s->solver, started->params[count].type, arg->token);
                        type_require_storage(s->solver, actual, expected, arg->token, STORE_CONVERTIBLE);
                    }
                }
                if (count != started->count) error(n->token, "start expects the function's arguments");
                return type_atom(s->solver, s->program->continuation->type, n->token);
            }
            if (n->a->kind == IDENT && builtin_start(scope->function->module, n->a->token) && !local_binding(scope->locals, n->a->token) &&
                held) {
                expression_type(s, scope, n->b->a, depth + 1);
                for (Node *arg = n->b->next; arg; arg = arg->next) {
                    if (arg->name || arg->mode) error(arg->token, "start expects the function's arguments");
                    expression_type(s, scope, arg->a, depth + 1);
                }
                return type_atom(s->solver, s->program->continuation->type, n->token);
            }
        }
        if ((principal_namespace(scope,n,"db",false) && is(n->name,"memory")) ||
            (principal_standard_call(scope,n,"db","memory") &&
             !builtin_named(scope->function,scope->locals,n,"memory"))) {
            if (n->b) error(n->token,"db.memory takes no arguments");
            if (scope->contract) error(n->token,"cannot inspect a database capability");
            type_effect_add(s->solver,scope->effects,1u << EFFECT_ALLOC,false);
            type_reason_add(s->solver,scope->effects,(1u << E_MEMORY) | (1u << E_DENIED));
            return type_database_memory(s->solver,n->token);
        }
        Token *thread = principal_thread_member(scope, n);
        if (thread) {
            if (scope->contract || scope->in_default) error(thread, "a contract cannot start or join a thread");
            if (is(thread, "available")) {
                if (n->b) error(thread, "thread.available takes no arguments");
                return type_atom(s->solver, I32, thread);
            }
            if (is(thread, "start")) return principal_thread_start(s, scope, n, thread, depth);
            if (is(thread, "join")) {
                if (!n->b || n->b->next || n->b->name || n->b->mode)
                    error(thread, "join expects one thread handle");
                TypeTermId handle = expression_type(s, scope, n->b->a, depth + 1);
                TypeTermId result = type_variable(s->solver, thread);
                EffectRowId worker = type_effect_row(s->solver, thread);
                type_require_subtype(s->solver, handle, type_thread_shape(s->solver, result, worker, thread), thread);
                // A worker's panic arrives as Panicked.
                type_handle_reasons(s->solver, worker, scope->effects, PANIC_MASK, thread);
                type_reason_defer(s->solver, scope->effects, (1u << E_PANICKED) | (1u << E_MEMORY));
                type_effect_open(s->solver, scope->effects, 0);
                return result;
            }
        }
        if (builtin_named(scope->function, scope->locals, n, "chaos")) {
            uint64_t threshold;
            (void)simulation_fault_name(n, &threshold);
            if (s->program->contexts || s->program->trials) {
                if (scope->contract) error(n->token, "a simulation choice requires an effectful expression");
                type_effect_add(s->solver, scope->effects, 0, true);
            }
            return type_atom(s->solver, BOOL, n->token);
        }
        bool sleep = builtin_named(scope->function, scope->locals, n, "sleep");
        bool clock = principal_namespace(scope, n, "clock", true);
        if (sleep || (clock && (is(n->name, "now") || is(n->name, "monotonic") || is(n->name, "sleep")))) {
            Token *name = n->kind == METHOD ? n->name : n->a->token;
            sleep |= is(name, "sleep");
            if (scope->contract) error(name, "a clock operation requires an effectful expression");
            if (sleep) {
                if (!n->b || n->b->name || n->b->next)
                    error(name, "sleep expects one duration");
                TypeTermId duration = expression_type(s, scope, n->b->a, depth + 1);
                TypeTermId target = type_atom(s->solver, duration_type(s->program, name), name);
                quantity_conversion_effect(s->solver, duration, target, scope->effects);
                type_require_storage(s->solver, duration, target, name, STORE_CONVERTIBLE);
            } else if (n->b) error(name, "clock reading takes no arguments");
            system_request(s, scope, sleep ? EFFECT_SLEEP : EFFECT_TIME, (1u << E_DENIED) | (1u << P_OVERFLOW),
                           sleep ? 1u << P_OVERFLOW : 0);
            return type_atom(s->solver, sleep ? VOID : instant_type(s->program, name), name);
        }
        Token *math = principal_math_member(scope, n);
        if (math) {
            Intrinsic kind = math_intrinsic_kind(math);
            unsigned arity = math_intrinsic_arity(kind), count = 0;
            TypeTermId args[3];
            for (Node *arg = n->b; arg; arg = arg->next) {
                if (arg->name || arg->mode || count >= arity)
                    error(math, "%s requires %u positional arguments", math->text, arity);
                args[count++] = expression_type(s, scope, arg->a, depth + 1);
            }
            if (count != arity) error(math, "%s requires %u positional arguments", math->text, arity);
            TypeTermId result = type_intrinsic_operation(s->solver, kind, args, count, scope->function->module, math);
            type_operator_effect_row(s->solver, scope->effects);
            return result;
        }
        if (n->kind == METHOD && n->a->kind == IDENT && is(n->name, "reset")) {
            const FlowBinding *local = local_binding(scope->locals, n->a->token);
            Type type = local ? type_single_atom(s->solver, local->type) : UNKNOWN;
            PoolLayout *layout = pool_layout(type);
            if (layout) {
                if (layout->node || layout->owner || n->b)
                    error(n->name, "only an arena supports reset() without arguments");
                if (!local->writable) error(n->name, "cannot modify an immutable arena");
                type_effect_add(s->solver, scope->effects, 0, true);
                return type_atom(s->solver, VOID, n->name);
            }
        }
        if (n->kind == METHOD && reverse_iterator_expression(n)) {
            if (n->b) error(n->name, "reverse_iter expects no arguments");
            TypeTermId item = principal_element(s, scope, n->a, NULL, depth + 1);
            EffectRowId effects = type_effect_row(s->solver, n->name);
            return type_iterable_shape(s->solver, item, effects, true, n->name);
        }
        if (n->kind == METHOD && is(n->name, "next") && n->a->kind == IDENT) {
            const FlowBinding *local = local_binding(scope->locals, n->a->token);
            if (local) {
                const TypeTerm *generator = type_term(s->solver, local->type);
                if (generator->kind == GENERATOR_SHAPE) {
                    if (n->b) error(n->name, "a stored generator only supports .next() without arguments");
                    type_effect_include(s->solver, generator->effects, scope->effects, n->name);
                    type_reason_add(s->solver, scope->effects, ABSENT_MASK);
                    return generator->result;
                }
                Function *paused = generator_of(type_single_atom(s->solver, local->type));
                if (paused) {
                    if (n->b) error(n->name, "a stored generator only supports .next() without arguments");
                    type_reason_add(s->solver, scope->effects, ABSENT_MASK);
                    return paused->yield_typed ? type_atom(s->solver, paused->yield_type, n->name)
                                               : type_variable(s->solver, n->name);
                }
            }
        }
        Token *random = principal_standard_call(scope, n, "stdlib", "rand");
        if (random && n->b) error(random, "rand takes no arguments");
        Function *provider = spawn ? NULL : request_provider(s, scope, n, random);
        if (random && !provider) {
            if (!provider_unknown(s, scope, RANDOM_SLOT))
                system_request(s, scope, EFFECT_RANDOM, 1u << E_RANDOM, 0);
            return type_atom(s->solver, I32, random);
        }
        // Primitive numeric parsing and stdin acquisition have declared
        // signatures, not user-method lookup or unconstrained call shapes.
        Type primitive = n->a->kind == IDENT ? (n->a->type ? n->a->type : type_name(n->a->token->text)) : UNKNOWN;
        bool local_binding_present = n->a->kind == IDENT && (scope_parameter(scope->function, n->a->token) >= 0 ||
                                            local_binding(scope->locals, n->a->token));
        if (n->kind == CALL && vector_type(primitive) && !local_binding_present) {
            unsigned count = 0, seen = 0, lanes = (unsigned)vector_lanes(primitive);
            TypeTermId args[MAX_VECTOR_LANES];
            for (Node *arg = n->b; arg; arg = arg->next) {
                unsigned index = count++;
                if (arg->name) {
                    const char *labels = "xyzw";
                    const char *label = strchr(labels, *arg->name->text);
                    if (lanes > 4 || !label || arg->name->length != 1 || (unsigned)(label - labels) >= lanes)
                        error(arg->name, "invalid vector lane name");
                    index = (unsigned)(label - labels);
                }
                if (index >= lanes || (seen & (1u << index)) || arg->mode || arg->a->kind == SPREAD)
                    error(arg->token, "extra or duplicate vector lane");
                seen |= 1u << index;
                args[index] = expression_type(s, scope, arg->a, depth + 1);
            }
            if (count != lanes) error(n->token, "vector constructor requires %u lanes", lanes);
            return type_vector_operation(s->solver, primitive, args, lanes, scope->function->module, n->token);
        }
        bool parse = n->kind == METHOD && is(n->name, "parse") && integer(primitive) && !local_binding_present;
        if (parse) {
            Node *arg = n->b;
            if (!arg || arg->next || arg->mode || arg->name || arg->a->kind == SPREAD)
                error(n->name, "integer parse expects one argument");
            TypeTermId input = expression_type(s, scope, arg->a, depth + 1);
            type_require_subtype(s->solver, input, type_atom(s->solver, STR | TAINT, n->name), n->name);
            type_reason_defer(s->solver, scope->effects, 1u << E_INTEGER);
            return type_atom(s->solver, primitive, n->name);
        }
        bool typed_read = n->kind == METHOD && integer(primitive) && !local_binding_present && is(n->name, "read_int");
        bool read_number = typed_read || principal_standard_call(scope, n, "stdio", "read_int");
        bool read_text = principal_standard_call(scope, n, "stdio", "read_line") != NULL;
        if (read_number || read_text) {
            Token *site = n->kind == METHOD ? n->name : n->a->token;
            Node *stream = n->b;
            if (!stream || stream->name || stream->mode || stream->a->kind != IDENT ||
                !is(stream->a->token, "stdin") || scope_parameter(scope->function, stream->a->token) >= 0 ||
                local_binding(scope->locals, stream->a->token))
                error(site, "%s requires stdin and an optional max byte count", site->text);
            Node *limit = stream->next;
            if (limit) {
                if (limit->next || !limit->name || !is(limit->name, "max") || limit->mode)
                    error(limit->token, "expected max byte count");
                TypeTermId value = expression_type(s, scope, limit->a, depth + 1);
                type_require_subtype(s->solver, value, type_atom(s->solver, I32, site), limit->token);
            }
            const Binding *io_binding=principal_io_binding(s,scope);
            if (io_binding && read_number) unsupported(site,"read_int with a custom io provider");
            if (io_binding) {
                Node supplied=*n;
                supplied.b=limit;
                TypeTermId value=principal_io_provider_call(s,scope,io_binding,&supplied,site,depth+1);
                type_require_subtype(s->solver,value,type_atom(s->solver,STR | TAINT,site),site);
                type_reason_defer(s->solver,scope->effects,1u << E_LONG);
                return type_atom(s->solver,STR | TAINT,site);
            }
            unsigned reasons = ABSENT_MASK | (1u << E_READ) | (1u << E_LONG);
            if (read_number) reasons |= (1u << E_INTEGER) | (1u << E_DENIED) | (1u << E_REVOKED);
            else reasons |= 1u << E_MEMORY;
            if (slot_provided(s->program, IO_SLOT)) type_effect_open(s->solver, scope->effects, ~0u);
            else type_reason_add(s->solver, scope->effects, reasons);
            type_effect_add(s->solver, scope->effects, (1u << EFFECT_READ) | (read_text ? 1u << EFFECT_ALLOC : 0), false);
            return type_atom(s->solver, read_text ? STR | TAINT : typed_read ? primitive : I32, site);
        }
        if (n->kind == CALL && !local_binding_present && string(primitive) && unqualified(primitive) != STR) {
            TypeTermId value;
            builtin_positional_terms(s, scope, n, &value, 1, depth, "text conversion expects one positional argument");
            TypeTermId result = type_text_conversion(s->solver, value, primitive, scope->function->module, n->a->token);
            type_operator_effect_row(s->solver, scope->effects);
            return result;
        }
        if (n->kind == METHOD && n->a->kind == IDENT && quantity(n->a->type)) {
            Quantity *q = quantity(n->a->type);
            if (!is(n->name, "parse") || !integer(q->scalar)) error(n->name, "expected an integer quantity parser");
            Node *arg = n->b;
            if (!arg || arg->next || arg->mode || arg->name)
                error(n->name, "quantity parse expects one argument");
            TypeTermId input = expression_type(s, scope, arg->a, depth + 1);
            type_require_subtype(s->solver, input, type_atom(s->solver, STR | TAINT, n->name), n->name);
            type_reason_add(s->solver, scope->effects, 1u << E_INTEGER);
            return type_atom(s->solver, n->a->type, n->name);
        }
        if (n->kind == METHOD && n->a->kind == IDENT) {
            bool indirect;
            Type type = principal_atomic(scope, n->a->token, &indirect);
            if (type) return principal_atomic_method(s, scope, n, type, indirect, depth);
        }
        if (scope->contract && n->kind == CALL && n->a->kind == IDENT && is(n->a->token, "old")) {
            if (scope->contract != P_POST) error(n->token, "old is only valid in a postcondition");
            Node *argument = n->b;
            if (!argument || argument->next || argument->mode || argument->name || argument->a->kind != IDENT)
                error(n->token, "old requires one parameter name");
            Token *name = argument->a->token;
            int index = scope_parameter(scope->function, name);
            if (index < 0) error(name, "old requires a function parameter");
            if (scope->function->params[index].atomic) error(name, "an atomic operation needs an executable body");
            return scope->parameters[index];
        }
        if (builtin_named(scope->function, scope->locals, n, "floordiv")) {
            TypeTermId values[2];
            builtin_positional_terms(s, scope, n, values, 2, depth, "floordiv expects two positional values");
            return symbolic_operation(s, scope, FLOOR_DIV, values[0], values[1], true, n->token);
        }
        if (builtin_named(scope->function, scope->locals, n, "str") ||
            (n->kind == CALL && n->a->kind == IDENT && n->a->type == STR)) {
            TypeTermId value;
            builtin_positional_terms(s, scope, n, &value, 1, depth, "str expects one positional argument");
            // Built-in formatting may allocate or reject an encoding;
            // it cannot introduce an arbitrary nominal failure.
            type_effect_open(s->solver, scope->effects, TEXT_FAILURES);
            return type_format_operation(s->solver, value, STR, scope->function->module, n->a->token);
        }
        if (!provider && principal_standard_call(scope, n, "stdio", "print"))
            return principal_output_call(s, scope, n, depth);
        if (builtin_named(scope->function, scope->locals, n, "disjoint")) {
            Node *arg = n->b;
            if (!arg || !arg->next || arg->next->next || arg->name || arg->next->name ||
                arg->mode || arg->next->mode)
                error(n->token, "disjoint expects two pointers");
            TypeTermId first = expression_type(s, scope, arg->a, depth + 1);
            TypeTermId second = expression_type(s, scope, arg->next->a, depth + 1);
            return type_disjoint_operation(s->solver, first, second, scope->function->module, n->token);
        }
        if (builtin_named(scope->function, scope->locals, n, "stream"))
            return principal_stream_store(s, scope, n, depth);
        if (builtin_named(scope->function, scope->locals, n, "prefetch")) {
            Node *arg = n->b;
            if (!arg || arg->name || arg->mode || (arg->next &&
                (arg->next->next || (arg->next->name && !is(arg->next->name, "locality")))))
                error(n->token, "prefetch takes a list or string and an optional locality");
            Node *address = arg->a;
            bool indexed = address->kind == INDEX;
            if (indexed && address->b->next) error(address->b->next->token, "built-in indexing requires exactly one index");
            TypeTermId base = expression_type(s, scope, indexed ? address->a : address, depth + 1);
            TypeTermId index = indexed ? expression_type(s, scope, address->b, depth + 1) : 0;
            TypeTermId locality = arg->next ? expression_type(s, scope, arg->next->a, depth + 1) : 0;
            return type_prefetch_operation(s->solver, base, index, indexed, locality, arg->next != NULL,
                                           scope->effects, scope->function->module, address->token);
        }
        if (builtin_named(scope->function, scope->locals, n, "free")) {
            Node *arg = n->b;
            if (!arg || arg->next || arg->mode || arg->name)
                error(n->token, "free expects one node pointer");
            TypeTermId pointer = expression_type(s, scope, arg->a, depth + 1);
            type_require_link_pointer(s->solver, pointer, true, n->token);
            type_effect_add(s->solver, scope->effects, 0, true);
            return type_atom(s->solver, VOID, n->token);
        }
        if (builtin_named(scope->function, scope->locals, n, "copy")) {
            TypeTermId value;
            builtin_positional_terms(s, scope, n, &value, 1, depth, "copy expects one positional argument");
            return type_copy_result(s->solver, value, scope->effects, n->token);
        }
        bool panic = builtin_named(scope->function, scope->locals, n, "panic");
        if (panic || builtin_named(scope->function, scope->locals, n, "err")) {
            Node *arg = n->b;
            if (!arg || arg->next || arg->name || arg->mode || arg->a->kind == SPREAD)
                unsupported(n->token, "these outcome arguments in principal inference");
            Token *built_in = constructed_name(n);
            Type made = built_in && scope_parameter(scope->function, built_in) < 0 &&
                        !local_binding(scope->locals, built_in) ?
                        constructed_failure(scope->function->module, built_in, panic ? PANIC : ERROR) : UNKNOWN;
            if (made >= 256)
                type_payload_add(s->solver, scope->effects, panic ? PANIC : ERROR, type_atom(s->solver, made, built_in), built_in);
            else if (made) type_reason_add(s->solver, scope->effects, 1u << made);
            if (made) return type_atom(s->solver, NEVER, n->token);
            TypeTermId payload = expression_type(s, scope, arg->a, depth + 1);
            Type exact = type_single_atom(s->solver, payload);
            if (string(exact) || arg->a->kind == INTERPOLATE ||
                (arg->a->kind == LITERAL && arg->a->token->kind == STRING)) {
                TypeTermId text = type_atom(s->solver, STR, n->token);
                type_require_subtype(s->solver, payload, text, arg->token);
                if (s->program->arch == ARCH_AMD64)
                    type_require_storage(s->solver, payload, text, arg->token, STORE_REASON);
                type_reason_add(s->solver, scope->effects, 1u << (panic ? P_CUSTOM : E_CUSTOM));
            } else type_payload_add(s->solver, scope->effects, panic ? PANIC : ERROR, payload, arg->token);
            return type_atom(s->solver, NEVER, n->token);
        }
        if (builtin_named(scope->function, scope->locals, n, "list") ||
            builtin_named(scope->function, scope->locals, n, "sum")) {
            Node *arg = n->b;
            bool sum = is(n->a->token, "sum");
            if (sum && arg && arg->a->kind == SPREAD) {
                TypeTermId list;
                builtin_positional_terms(s, scope, n, &list, 1, depth, "sum expects one positional list argument");
                return principal_split_sum(s, scope, list, NULL, n->a->token, depth);
            }
            if (arg && !arg->name && !arg->mode && arg->a->kind != GENERATOR &&
                arg->a->kind != SPREAD && !reverse_iterator_expression(arg->a)) {
                TypeTermId source = expression_type(s, scope, arg->a, depth + 1);
                // A stored/yielding callable is a nominal iterator, not a
                // list. Consume its solved element through the same
                // iterable constraint used for comprehensions and loops.
                if (generator_of(type_single_atom(s->solver, source))) {
                    if (arg->next) error(arg->next->token, "collection over a generator does not accept reduction options");
                    TypeTermId item = type_variable(s->solver, arg->token);
                    TypeTermId iterable = type_iterable_shape(s->solver, item, scope->effects, false, arg->token);
                    type_require_subtype(s->solver, source, iterable, arg->token);
                    type_effect_add(s->solver, scope->effects, 0, true);
                    if (!sum) return type_list_shape(s->solver, item, n->token);
                    return type_generator_sum(s->solver, item, scope->effects, scope->function->module, n->a->token);
                }
                if (sum) return principal_split_sum(s, scope, source, arg->next, n->a->token, depth);
            }
            if (!arg || arg->next || arg->name || arg->mode ||
                (arg->a->kind != GENERATOR && !reverse_iterator_expression(arg->a)))
                unsupported(n->token, "this collection builtin call in principal inference");
            unsigned item;
            if (sum && arg->a->kind == GENERATOR) {
                unsigned generator = principal_generator(s, scope, arg->a, depth + 1, true);
                item = type_variable(s->solver, arg->token);
                unsigned iterable = type_iterable_shape(s->solver, item, scope->effects, false, arg->token);
                type_require_subtype(s->solver, generator, iterable, arg->token);
            } else {
                item = principal_element(s, scope, arg->a, NULL, depth);
            }
            type_effect_add(s->solver, scope->effects, 0, true);
            if (!sum) return type_list_shape(s->solver, item, n->token);
            return type_generator_sum(s->solver, item, scope->effects, scope->function->module, n->a->token);
        }
        int variant;
        Record *aggregate = aggregate_target(scope, n, &variant);
        Function *named = NULL;
        TypeTermId constructed_target = 0, constructor_formals[MAX_ARGS];
        unsigned constructor_count = 0;
        Record *model = aggregate ? record_model(aggregate) : NULL;
        if (model && model->constructor && variant < 0) {
            named = model->constructor;
            if (aggregate != model) {
                const RecordApplication *app = aggregate->application;
                constructor_count = app->count;
                if (constructor_count > MAX_ARGS) error(n->token, "too many constructor type arguments");
                for (unsigned j = 0; j < constructor_count; ++j) {
                    Type argument = app->arguments[j];
                    constructor_formals[j] = argument & SIZE_ARGUMENT ?
                        type_size(s->solver, argument & ~SIZE_ARGUMENT, n->token) :
                        generic_component(s, argument, scope->function->module, n->token, depth + 1, scope->formals);
                }
                if (aggregate->application->open) {
                    if (!scope->formals) unsupported(n->token, "this open constructor application in principal inference");
                    constructed_target = generic_application(s, aggregate->type, scope->formals,
                                                             scope->function->module, n->token, depth + 1);
                } else constructed_target = concrete_shape(s, aggregate->type, scope->function->module, n->token, depth + 1);
            }
            if (scope->contract) error(n->token, "contract requires a pure expression");
            if (private_name(named->name) && scope->function->module != named->module)
                error(n->token, "private constructor for %s", aggregate->name->text);
        } else if (aggregate) return principal_aggregate(s, scope, n, aggregate, variant, depth);
        if (!named) named = provider ? provider : plain_call(scope->function, scope->locals, n);
        if (named && context_has_mocks(scope->context)) {
            Check lookup = {.context=scope->context};
            // A mock implements the original specialization's success
            // signature, even if this replacement only fails. Infer
            // against that original contract; do not commit to closed
            // effects for a context-specific replacement. Its actual
            // body, outcomes and effect bounds are checked by mock_contract
            // and the ordinary specialization before code generation.
            if (context_function(&lookup,named) != named)
                type_effect_add(s->solver,scope->effects,0,true);
        }
        if (named && !spawn && named->yields && !named->member && !named->test && !named->implicit &&
            (n->kind == CALL ? !named->receiver : named->receiver != NULL)) {
            if (n->kind == METHOD) expression_type(s, scope, n->a, depth + 1);
            for (Node *arg = n->b; arg; arg = arg->next) expression_type(s, scope, arg->a, depth + 1);
            prepare_generator(s->program, named, depth + 1);
            return type_atom(s->solver, generator_type(named), n->token);
        }
        if (!named && n->kind == CALL && n->a->kind == IDENT &&
            scope_parameter(scope->function, n->a->token) < 0 && !local_binding(scope->locals, n->a->token))
            unsupported(n->token, "this named application in principal inference");
        unsigned callee;
        if (constructor_count) {
            const PrincipalScope *recursive = scope;
            while (recursive && recursive->function != named) recursive = recursive->parent;
            if (recursive) {
                if (!recursive->formals) fatal("missing recursive constructor formals");
                for (unsigned j = 0; j < constructor_count; ++j)
                    type_require_same(s->solver, recursive->formals[j], constructor_formals[j], n->token);
                callee = named_type(s, scope, named, n->token, depth);
            } else callee = infer_function_bound(s, named, scope, depth + 1, NULL, NULL,
                                                   constructor_formals, constructor_count);
        } else callee = named ? named_type(s, scope, named, n->token, depth) :
                                expression_type(s, scope, n->a, depth + 1);
        if (constructed_target)
            type_require_subtype(s->solver, type_term(s->solver, callee)->result, constructed_target, n->token);
        PrincipalCallable *closure = !named && n->kind == CALL ? known_callable(s, callee) : NULL;
        if (closure) {
            named = closure->function;
            if (closure->called)
                callee = named->owner ? infer_function(s, named, scope, depth + 1, closure->captures, closure->writable) :
                                       named_type(s, scope, named, n->token, depth);
            closure->called = true;
        }
        if (spawn && (!named || named->receiver || operator_function(named) || named->test))
            error(spawn->token, "spawn requires a named function call or a lambda binding");
        Type measure = n->kind == METHOD && !named ? type_single_atom(s->solver, callee) : UNKNOWN;
        if (n->kind == METHOD && !named && n->b && is(n->name, "sum")) {
            bool reduction_directive = false;
            for (Node *arg = n->b; arg; arg = arg->next)
                reduction_directive |= arg->mode ||
                    builtin_named(scope->function, scope->locals, arg->a, "split");
            if ((sequence(measure) && !string(measure)) ||
                type_term(s->solver, callee)->kind == LIST_SHAPE || (!measure && reduction_directive))
                return principal_split_sum(s, scope, callee, n->b, n->name, depth);
        }
        bool deferred_unit = !measure && n->kind == METHOD && !named && is(n->name, "to") && n->b &&
            unit_target_not_local(scope, n->b->a, 0) && unit_target_candidate(scope->function->module, n->b->a, 0);
        if (quantity(measure) || deferred_unit) {
            if (!is(n->name, "to")) error(n->name, "unknown method '%s' on %s", n->name->text, type_string(measure));
            Node *arg = n->b;
            if (!arg || arg->name) error(n->name, "expected .to(unit, floor) or .to(unit, round)");
            Unit *unit = unit_target(s->program, scope->function->module, arg->a);
            unsigned mode = UNIT_EXACT;
            if (arg->next) {
                arg = arg->next;
                if (arg->next || arg->name || arg->a->kind != IDENT)
                    error(n->name, "expected a single rounding mode, floor or round");
                if (is(arg->a->token, "floor")) mode = UNIT_FLOOR;
                else if (is(arg->a->token, "round")) mode = UNIT_ROUND;
                else error(arg->a->token, "expected floor or round");
            }
            type_effect_add(s->solver, scope->effects, 0, true);
            TypeTermId result = type_quantity_to(s->solver, callee, unit, mode, scope->function->module, n->name);
            type_operator_effect_row(s->solver, scope->effects);
            return result;
        }
        const TypeTerm *callee_signature = type_term(s->solver, callee);
        unsigned result = n->kind == METHOD && !named ? 0 :
            callee_signature->kind == FUNCTION_SHAPE &&
            (known_callable(s, callee_signature->result) ||
             type_single_atom(s->solver, callee_signature->result) == NEVER) ?
            callee_signature->result : type_variable(s->solver, n->token);
        TypeTermId args[MAX_ARGS];
        TypeCallArgument metadata[MAX_ARGS];
        unsigned count = 0;
        bool order_reverse = false, order_key = false;
        bool deferred = named && deferred_named_spread(scope, named, n, closure);
        const PrincipalMethod *method_contract = n->kind == METHOD && !named ? principal_method(s,callee,n->name) : NULL;
        Function *interface_method = n->kind == METHOD && !named && !method_contract ?
            principal_interface_method(type_single_atom(s->solver,callee),n->name) : NULL;
        if (method_contract || interface_method) {
            Function *signature=method_contract ? (Function *)method_contract->signature : interface_method;
            TypeTermId arrow=method_contract ? method_contract->arrow : principal_interface_arrow(s,signature,n->name,depth);
            count=named_arguments(s,scope,signature,arrow,n,args,depth,NULL);
        } else if (named && !deferred) {
            count = named_arguments(s, scope, named, callee, n, args, depth, closure);
        } else if (deferred || n->kind != METHOD) {
            if (deferred)
                remember_callable(s, callee, named, closure ? closure->captures : NULL,
                                  closure ? closure->writable : NULL, closure ? closure->contextual : scope->contextual,
                                  closure ? closure->root_context : scope->function == s->root && !scope->contextual);
            count = application_arguments(s, scope, n, args, metadata, depth);
        } else {
            bool list_order = (is(n->name, "sort") || is(n->name, "sorted")) &&
                (!measure || type_plain_list(measure)) && !principal_method(s, callee, n->name);
            for (Node *arg = n->b; arg; arg = arg->next) {
                if (list_order && arg->name && is(arg->name, "reverse") && !arg->mode && arg->a->kind != SPREAD) {
                    order_reverse = true;
                    TypeTermId direction = expression_type(s, scope, arg->a, depth + 1);
                    type_require_subtype(s->solver, direction, type_atom(s->solver, BOOL | TAINT, arg->token), arg->token);
                    continue;
                }
                if (list_order && arg->name && is(arg->name,"key") && !arg->mode && arg->a->kind != SPREAD) {
                    if (order_key || count) error(arg->token,"sort accepts one key callback");
                    order_key = true;
                    args[count++] = expression_type(s,scope,arg->a,depth+1);
                    continue;
                }
                if (order_key) error(arg->token,"sort takes only key and reverse");
                if (arg->name || arg->mode || arg->a->kind == SPREAD || count == MAX_ARGS)
                    unsupported(arg->token, "these arguments in principal inference");
                args[count++] = expression_type(s, scope, arg->a, depth + 1);
            }
        }
        if (n->kind == METHOD && !named) {
            const PrincipalMethod *contract = principal_method(s, callee, n->name);
            if (contract) {
                const TypeTerm *signature = type_term(s->solver, contract->arrow);
                if (count != signature->count)
                    error(n->token, "method '%s' expects %u arguments", n->name->text, signature->count);
                const TypeTermId *inputs = type_arguments_of(signature);
                unsigned output = signature->result;
                EffectRowId effects = signature->effects;
                for (unsigned j = 0; j < count; ++j)
                    type_require_subtype(s->solver, args[j], inputs[j], n->token);
                type_effect_include(s->solver, effects, scope->effects, n->token);
                return output;
            }
            // Effects and the concrete implementation are checked by the existing dispatch graph.
            result = type_method_operation(s->solver, callee, args, count, scope->function->module,
                                                    n->name, n->token);
            type_method_read_only(s->solver, !principal_writable_root(scope, n->a));
            if (order_reverse) type_method_reverse_option(s->solver);
            if (order_key) type_method_key_option(s->solver);
            type_operator_lowered(s->solver, scope->effects);
            return result;
        }
        EffectRowId effects = type_effect_row(s->solver, n->token);
        if (!named && type_term(s->solver, callee)->kind != FUNCTION_SHAPE)
            type_defer_callable_effect(s->solver, callee, effects);
        TypeTermId callable = named && !deferred ? type_function(s->solver, args, count, result, effects, n->token) :
            type_function_application(s->solver, args, metadata, count, result, effects, n->token);
        type_require_subtype(s->solver, callee, callable, n->token);
        if (spawn) {
            TypeTermId task = spawn->mode ? type_task_shape(s->solver, result, effects, spawn->token) :
                                            principal_task(s, scope, spawn, result, effects);
            bool context_known = !s->program->contexts || scope->handler_context_known;
            Context *worker_context = named && context_known && s->program->contexts ?
                function_context(s->program, named, scope->context) : NULL;
            type_task_bind_worker(s->solver, task, named, callee, worker_context, context_known);
            return task;
        }
        type_effect_include(s->solver, effects, scope->effects, n->token);
        if (constructed_target) {
            type_require_subtype(s->solver, result, constructed_target, n->token);
            return constructed_target;
        }
        return result;
    }
    case MATCH: {
        if (n->mode || n->name) unsupported(n->token, "this match form in principal inference");
        if (n->type) return principal_pattern_match(s, scope, n, depth);
        OutcomeSubject subject = outcome_subject(s, scope, n, depth);
        unsigned count = 0;
        for (Node *arm = n->b; arm; arm = arm->next) ++count;
        TypeTermId *arms = allocate(count * sizeof(*arms));
        unsigned index = 0;
        for (Node *arm = n->b; arm; arm = arm->next) {
            PrincipalScope branch = *scope;
            branch.locals = outcome_bindings(s, scope, arm, &subject);
            arms[index++] = expression_type(s, &branch, arm->a, depth + 1);
        }
        return type_match_join(s->solver, arms, count, scope->function->module, n->token);
    }
    case COALESCE: {
        Node *fallback = n->b;
        if (n->a->kind == FIELD && n->a->a->kind == IDENT) {
            Token *name = n->a->a->token;
            int at = scope_parameter(scope->function, name);
            if (at >= 0 && !local_binding(scope->locals, name) && scope->function->params[at].rest == KEYWORD_REST) {
                TypeTermId source = expression_type(s, scope, n->a->a, depth + 1);
                TypeTermId result = type_variable(s->solver, n->token);
                TypeTermId requirement = type_keyword_field(s->solver, n->a->name, result, scope->effects);
                PrincipalKeywordFallback *entry = allocate(sizeof(*entry));
                *entry = (PrincipalKeywordFallback){.requirement = requirement, .fallback = fallback,
                    .scope = retain_keyword_scope(scope, n->token, 0), .depth = depth,
                    .next = s->keyword_fallbacks};
                if (scope->early_return && !scope->contract && !scope->in_default) {
                    PrincipalExit *exit = scope->early_return;
                    if (!exit->used) {
                        exit->result = type_variable(s->solver, n->token);
                        exit->used = true;
                    }
                    entry->accepts_return = true;
                    entry->return_target = exit->result;
                }
                s->keyword_fallbacks = entry;
                type_require_subtype(s->solver, source, requirement, n->token);
                return result;
            }
        }
        bool loop_exit = fallback->kind == BREAK || fallback->kind == CONTINUE;
        if (loop_exit && (!scope->in_loop || scope->contract || scope->in_default))
            error(fallback->token, "loop-control fallback requires an enclosing loop body");
        PrincipalScope subject = *scope;
        subject.effects = type_effect_row(s->solver, n->token);
        unsigned left = expression_type(s, &subject, n->a, depth + 1);
        type_handle_reasons(s->solver, subject.effects, scope->effects, ABSENT_MASK, n->token);
        if (loop_exit) return left;
        if (fallback->kind == RETURN) {
            if (!scope->early_return || scope->in_default || scope->contract)
                unsupported(fallback->token, "this early return in principal inference");
            PrincipalExit *destination = scope->early_return;
            TypeTermId returned = principal_return_value(s, scope, fallback, depth + 1);
            if (!destination->used) {
                destination->result = type_variable(s->solver, fallback->token);
                destination->used = true;
            }
            type_require_subtype(s->solver, returned, destination->result, fallback->token);
            return left;
        }
        unsigned right = expression_type(s, scope, fallback, depth + 1);
        if (type_term(s->solver, left)->kind == LITERAL_SHAPE ||
            type_term(s->solver, right)->kind == LITERAL_SHAPE)
            return type_contextual_join(s->solver, left, right, scope->function->module, n->token);
        unsigned result = type_variable(s->solver, n->token);
        type_require_subtype(s->solver, left, result, n->a->token);
        type_require_subtype(s->solver, right, result, fallback->token);
        return result;
    }
    case CONDITIONAL: {
        unsigned condition = expression_type(s, scope, n->b, depth + 1);
        type_require_subtype(s->solver, condition, type_atom(s->solver, BOOL | TAINT, n->b->token), n->b->token);
        unsigned yes = expression_type(s, scope, n->a, depth + 1);
        unsigned no = expression_type(s, scope, n->c, depth + 1);
        const TypeTerm *predicate = type_term(s->solver, condition);
        if (predicate->kind != ATOM_SHAPE || predicate->atom != BOOL)
            return type_conditional_join(s->solver, condition, yes, no, scope->function->module, n->token);
        if (yes == no) return yes;
        if (type_term(s->solver, yes)->kind == LITERAL_SHAPE ||
            type_term(s->solver, no)->kind == LITERAL_SHAPE)
            return type_contextual_join(s->solver, yes, no, scope->function->module, n->token);
        unsigned result = type_variable(s->solver, n->token);
        type_require_subtype(s->solver, yes, result, n->a->token);
        type_require_subtype(s->solver, no, result, n->c->token);
        return result;
    }
    default:
        unsupported(n->token, "this expression in principal inference");
    }
}

static void print_shape(const Inference *s, unsigned id) {
    const TypeTerm *t = type_term(s->solver, id);
    switch (t->kind) {
    case VARIABLE_SHAPE: printf("t%u", t->ordinal); break;
    case LITERAL_SHAPE: case ATOM_SHAPE: printf("%s", type_string(t->atom)); break;
    case FUNCTION_SHAPE:
        printf("(");
        for (unsigned i = 0; i < t->count; ++i) {
            if (i) printf(", ");
            if (t->call_application && t->call_arguments) {
                if (t->call_arguments[i].spread || t->call_arguments[i].named_spread) printf("...");
                if (t->call_arguments[i].name) printf("%s=", t->call_arguments[i].name->text);
            }
            print_shape(s, type_arguments_of(t)[i]);
        }
        printf(") -> ");
        print_shape(s, t->result);
        break;
    case LAYOUT_SHAPE: printf("value layout"); break;
    case CAPTURE_WRITE_SHAPE: printf("mutable scalar or plain record capture"); break;
    case COPY_EFFECT_SHAPE:
        printf("copyable representation");
        if (t->exact_result) { printf(" -> "); print_shape(s, t->result); }
        break;
    case PRINTABLE_SHAPE: printf("printable representation"); break;
    case REST_TUPLE_SHAPE: printf("%s rest tuple", t->member ? "keyword" : "positional"); break;
    case TEXT_CAPACITY_SHAPE:
        printf("%s[", type_string(t->atom));
        print_shape(s, type_arguments_of(t)[0]);
        printf("]");
        break;
    case FIXED_GUARD_SHAPE:
        printf("checked fixed input -> ");
        print_shape(s, t->result);
        break;
    case REFINEMENT_GUARD_SHAPE:
        printf("refinement proof -> ");
        print_shape(s, t->result);
        break;
    case SIZE_SHAPE:
        printf("%u", t->atom & ~SIZE_ARGUMENT);
        break;
    case REST_SPREAD_SHAPE:
        printf("typed rest spread -> ");
        print_shape(s, t->result);
        break;
    case APPLICATION_SHAPE:
        printf("%s(", record(t->atom)->name->text);
        for (unsigned j = 0; j < t->count; ++j) {
            if (j) printf(", ");
            print_shape(s, type_arguments_of(t)[j]);
        }
        printf(")");
        break;
    case RECORD_SHAPE:
        if (t->atom && record(t->atom) && record(t->atom)->application &&
            !record(t->atom)->application->open) {
            printf("%s", type_string(t->atom));
            break;
        }
        printf("{");
        for (unsigned j = 0; j < t->count; ++j) {
            if (j) printf(", ");
            const TypeTerm *field = type_term(s->solver, type_arguments_of(t)[j]);
            printf("%s: ", field->field->text);
            print_shape(s, field->result);
        }
        printf("}");
        break;
    case VARIANT_SHAPE:
        printf("%s(", t->field->text);
        for (unsigned j = 0; j < t->count; ++j) {
            if (j) printf(", ");
            TypeTermId item = type_arguments_of(t)[j];
            if (item == UINT32_MAX) printf("_");
            else print_shape(s, item);
        }
        printf(")");
        break;
    case TYPE_LIST_SHAPE: case NOMINAL_INTERFACE_SHAPE: printf("%s", t->rule->name->text); break;
    case PATTERN_BIND_SHAPE:
        printf("bind %s: ", t->field->text);
        print_shape(s, t->result);
        break;
    case POINTER_PATTERN_SHAPE:
        printf("%spointer(", t->atom & CONST_POINTER ? "const " : "");
        print_shape(s, t->result);
        printf(")");
        break;
    case TASK_SHAPE: case THREAD_SHAPE: case GENERATOR_SHAPE: case ITERABLE_SHAPE:
        printf("%s(", t->kind == TASK_SHAPE ? "task" : t->kind == THREAD_SHAPE ? "thread" : t->kind == GENERATOR_SHAPE ? "generator" : "iterable");
        print_shape(s, t->result);
        printf(")");
        break;
    case TUPLE_SHAPE:
        printf("(");
        for (unsigned i = 0; i < t->count; ++i) {
            if (i) printf(", ");
            if (t->tuple_names) printf("%s: ", t->tuple_names[i]->text);
            print_shape(s, type_arguments_of(t)[i]);
        }
        printf(")");
        break;
    case LIST_SHAPE:
        printf("list(");
        print_shape(s, t->result);
        printf(")");
        if (t->count) {
            printf("[");
            print_shape(s, type_arguments_of(t)[0]);
            printf("]");
        }
        break;
    case TABLE_SHAPE:
        printf("%s%s(", t->flat ? "flat " : "", t->dictionary ? "dict" : "set");
        print_shape(s, type_arguments_of(t)[0]);
        if (t->dictionary) {
            printf(", ");
            print_shape(s, t->result);
        }
        printf(")");
        break;
    case DATABASE_OP_SHAPE:
        printf("database operation %s -> ", t->field->text);
        print_shape(s, t->result);
        break;
    case DATABASE_ROW_SHAPE:
        printf("trusted flat database row");
        break;
    case DATABASE_MEMORY_SHAPE:
        printf("local memory catalog with schema ");
        print_shape(s,t->result);
        break;
    case POINTER_FIELD_SHAPE:
        printf("%s pointer field %s (presence and lifetime proof) -> ", t->writable ? "writable" : "readable", t->field->text);
        print_shape(s, t->result);
        break;
    case LINK_POINTER_SHAPE:
        printf("%s linked node pointer", t->writable ? "live mutable" : "nullable");
        break;
    case POOL_ANCHOR_SHAPE:
        printf("%s allocator for %s", t->writable ? "mutable borrowed" : "local", type_string(t->atom));
        if (t->count) printf(" through field %s", t->field->text);
        break;
    case DEREF_SHAPE:
        printf("%s* -> ", t->writable ? "writable " : "readable ");
        print_shape(s, t->result);
        break;
    case TABLE_ITEMS_SHAPE:
        printf("dictionary items -> ");
        print_shape(s, t->result);
        break;
    case SLICE_SHAPE: {
        Node *slice = t->literal;
        Node *bounds[] = {slice->b, slice->c};
        printf("slice[");
        for (unsigned j = 0; j < 2; ++j) {
            if (j) printf(":");
            if (bounds[j]) print_shape(s, type_arguments_of(t)[j]);
        }
        printf("] -> ");
        print_shape(s, t->result);
        break;
    }
    case INDEX_SHAPE:
        printf("%s[", t->borrow_index ? "borrowable" : t->member ? "member" : t->writable ? "writable" : "readable");
        for (unsigned j = 0; j < t->count - t->write_value; ++j) {
            if (j) printf(", ");
            print_shape(s, type_arguments_of(t)[j]);
        }
        printf("]");
        if (t->write_value) {
            printf(" = ");
            print_shape(s, type_arguments_of(t)[t->count - 1]);
        }
        printf(" -> ");
        print_shape(s, t->result);
        break;
    case KEYWORD_FIELD_SHAPE:
        printf("keyword {%s?: ", t->field->text);
        print_shape(s, t->result);
        printf("}");
        break;
    case FIELD_SHAPE:
        printf("{%s%s: ", t->writable ? "writable " : "", t->field->text);
        print_shape(s, t->result);
        printf("}");
        break;
    }
}

/*
 * Collect lexical storage and control-flow constraints in the symbolic graph.
 */
static const unsigned flow_unknown = UINT32_MAX;

typedef struct {
    unsigned result;
    bool valid, returned, complete, joined;
    uint64_t assigned;
} ResultFlow;

typedef struct FlowLabelScope {
    const struct FlowLabelScope *outer;
    Node *body;
} FlowLabelScope;

typedef struct {
    unsigned (*expression)(void *, const FlowBinding *, Node *, unsigned, bool);
    bool (*evaluate)(void *, const FlowBinding *, Node *, unsigned, bool *);
    bool (*tuple_binding)(void *, unsigned, Node *, TypeTermId *);
    unsigned (*iterate)(void *, const FlowBinding *, Node *, Node *, unsigned);
    bool (*loop_bound)(void *, const FlowBinding *, Node *, unsigned);
    bool (*test)(void *, unsigned, Token *);
    bool (*store)(void *, unsigned, const FlowBinding *, Token *);
    bool (*update)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    bool (*write_place)(void *, const FlowBinding *, Node *, unsigned);
    unsigned (*annotation)(void *, unsigned, Type, Node *, Token *);
    unsigned (*freeze)(void *, unsigned, Token *);
    unsigned (*join)(void *, unsigned, unsigned, bool, Token *);
    bool (*step)(void *, Token *, unsigned);
    void (*reject)(Token *, const char *);
    ResultFlow (*match_statement)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    void (*predicate_clause)(void *, const FlowBinding *, Node *, Reason, unsigned);
    unsigned (*bare_result)(void *, Token *);
    const FlowBinding *(*bind_iteration)(void *, const FlowBinding *, unsigned, Node *);
    unsigned (*atomic_declaration)(void *, const FlowBinding *, Node *, unsigned);
    unsigned (*tail_result)(void *, const FlowBinding *, Node *, unsigned);
    ResultFlow (*precheck)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    ResultFlow (*loop_body)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    unsigned (*fixed_binding)(void *, const FlowBinding *, Node *, unsigned, const FlowBinding *);
    uint64_t (*assigned_outputs)(void *);
    void (*set_outputs)(void *, uint64_t);
    unsigned (*return_result)(void *, const FlowBinding *, Node *, unsigned);
    bool (*redeclare)(void *, const FlowBinding *, Type, Token *);
    ResultFlow (*apply_scope)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    ResultFlow (*parallel_scope)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    bool (*parameter_storage)(void *, Token *, FlowBinding *);
    bool (*goto_statement)(void *, const FlowBinding *, Node *, unsigned);
    const FlowLabelScope *(*set_label_scope)(void *, const FlowLabelScope *);
    bool (*fuel_binding)(void *, const FlowBinding *, Node *, unsigned, FlowBinding *);
    bool (*discard)(void *, const FlowBinding *, Node *, unsigned, bool *);
    void (*row_layout)(void *, unsigned, Node *, Token *);
    void (*objective)(void *, const FlowBinding *, Node *, unsigned);
    bool (*excluded_condition)(void *, const FlowBinding *, Node *);
    unsigned (*view_initializer)(void *, const FlowBinding *, Node *, unsigned);
    ResultFlow (*cpu_scope)(void *, const FlowBinding *, Node *, unsigned, unsigned);
    ResultFlow (*comptime_branch)(void *, const FlowBinding *, Node *, unsigned, unsigned);
} FlowDriver;

static void flow_set_outputs(const FlowDriver *driver, void *state, uint64_t assigned) {
    if (driver->set_outputs) driver->set_outputs(state, assigned);
}

static uint64_t output_bit(const FlowBinding *binding) {
    return binding->output ? named_output_bit(binding->output - 1) : 0;
}


static void merge_result(const FlowDriver *driver, void *driver_state, ResultFlow *flow,
                         unsigned type, Token *site) {
    if (flow->returned && flow->result != type) {
        // The accumulator is private to this flow. Adding another lower
        // bound to it is the same algebraic join, without constructing a
        // chain of pairwise joins and quadratic transitive constraints.
        flow->result = driver->join(driver_state, flow->result, type, flow->joined, site);
        flow->joined = true;
    } else
        flow->result = type;
    flow->returned = true;
}

static bool loop_clauses(const FlowDriver *driver, void *state, const FlowBinding *scope,
                         Node *n, unsigned depth) {
    if (n->bound && (!driver->loop_bound || !driver->loop_bound(state, scope, n->bound, depth)))
        return false;
    for (Node *clause = n->invariants; clause; clause = clause->next) {
        if (driver->predicate_clause) {
            driver->predicate_clause(state, scope, clause, P_INVARIANT, depth);
            continue;
        }
        unsigned condition = driver->expression(state, scope, clause, depth, false);
        if (condition == flow_unknown || !driver->test(state, condition, clause->token)) return false;
    }
    return true;
}

/* The parser records the number of labels in an ordinary block. Label
 * namespaces and crossing declarations/handlers are checked by the shared
 * control-flow checker; the principal pass still constrains every label
 * body and selector without treating label names as lexical values. */
static bool principal_block(Node *n) {
    if (!n || n->kind != BLOCK) return false;
    if (!n->mode) return true;
    unsigned labels = 0;
    for (Node *child = n->a; child; child = child->next) labels += child->kind == GOTO_LABEL;
    return n->mode > 0 && labels == (unsigned)n->mode;
}

/* A literally true bounded loop without a normal escape cannot
 * contribute a fallthrough success value. Conservatively reject any
 * break or label transfer in its body (even nested control flow) and
 * bound the analysis work. The concrete loop checker still proves the
 * termination bound and emits LoopBoundExceeded when necessary. */
static bool loop_has_normal_escape(Node *body, unsigned depth, unsigned *budget) {
    if (depth >= PRINCIPAL_DEPTH) return true;
    for (Node *n = body; n; n = n->next) {
        if (!*budget) return true;
        --*budget;
        if (n->kind == BREAK || n->kind == GOTO || n->kind == GOTO_LABEL) return true;
        Node *children[] = {n->a,n->b,n->c,n->d,n->bound,n->invariants};
        for (unsigned j = 0; j < sizeof(children)/sizeof(*children); ++j)
            if (children[j] && loop_has_normal_escape(children[j],depth+1,budget)) return true;
    }
    return false;
}

static ResultFlow collect_flow_inner(const FlowDriver *, void *, Function *,
                                     const FlowBinding *, Node *, unsigned, unsigned);

static ResultFlow collect_flow(const FlowDriver *driver, void *driver_state, Function *function,
                               const FlowBinding *bindings, Node *body, unsigned depth, unsigned loops) {
    FlowLabelScope scope = {.body = body};
    if (driver->set_label_scope)
        scope.outer = driver->set_label_scope(driver_state, &scope);
    ResultFlow result = collect_flow_inner(driver, driver_state, function, bindings, body, depth, loops);
    if (driver->set_label_scope)
        driver->set_label_scope(driver_state, scope.outer);
    return result;
}

static ResultFlow collect_flow_inner(const FlowDriver *driver, void *driver_state, Function *function,
                                     const FlowBinding *bindings, Node *body, unsigned depth, unsigned loops) {
    FlowBinding locals[INLINE_LOCALS];
    unsigned count = 0;
    ResultFlow flow = {.valid = true, .assigned = driver->assigned_outputs ? driver->assigned_outputs(driver_state) : 0};
    for (Node *n = body; n; n = n->next) {
        flow_set_outputs(driver, driver_state, flow.assigned);
        if (!driver->step(driver_state, n->token, depth)) return (ResultFlow){0};
        if (n->kind == GOTO_LABEL && driver->goto_statement) {
            // A label is a new basic-block entry, so even a preceding
            // unconditional transfer/return is not the end of this body.
            if (!driver->goto_statement(driver_state, bindings, n, depth)) return (ResultFlow){0};
            flow.complete = false;
            continue;
        }
        if (flow.complete) {
            driver->reject(n->token, "statements after a return in principal inference");
            return (ResultFlow){0};
        }
        if (n->kind == GOTO && driver->goto_statement) {
            if (!driver->goto_statement(driver_state, bindings, n, depth)) return (ResultFlow){0};
            flow.complete = true;
        } else if (n->kind == ATOMIC_DECL && driver->atomic_declaration) {
            if (scope_parameter(function, n->name) >= 0 || local_binding(bindings, n->name) ||
                global_atomic(function->module, n->name))
                error(n->name, "an atomic declaration cannot shadow a binding");
            unsigned type = driver->atomic_declaration(driver_state, bindings, n, depth);
            FlowBinding *entry = count < INLINE_LOCALS ? &locals[count++] : allocate(sizeof(*entry));
            *entry = (FlowBinding){.name = n->name, .type = type, .previous = bindings, .atomic = n->type};
            bindings = entry;
        } else if (n->kind == ASSIGN && (n->mode == 1 || n->mode == 2) && n->a->kind == TUPLE &&
            !n->type && !n->name && !n->bound && driver->tuple_binding) {
            unsigned tuple = driver->expression(driver_state, bindings, n->b, depth, false);
            if (tuple == flow_unknown) return (ResultFlow){0};
            TypeTermId fields[MAX_ARGS];
            if (!driver->tuple_binding(driver_state, tuple, n->a, fields)) return (ResultFlow){0};
            unsigned i = 0;
            for (Node *p = n->a->a; p; p = p->next, ++i) {
                Node *place = p->a;
                Token *name = place->token;
                if (place->kind != IDENT || scope_parameter(function, name) >= 0 || local_binding(bindings, name)) {
                    driver->reject(name, "this tuple binding in principal inference");
                    return (ResultFlow){0};
                }
                if (is(name, "_")) continue;
                unsigned item = fields[i];
                FlowBinding *entry = count < INLINE_LOCALS ? &locals[count++] : allocate(sizeof(*entry));
                *entry = (FlowBinding){.name = name, .type = item, .previous = bindings, .writable = n->mode == 2};
                bindings = entry;
            }
        } else if (n->kind == ASSIGN && !n->mode && n->a->kind == TUPLE &&
                   !n->type && !n->name && !n->bound && driver->tuple_binding) {
            unsigned tuple = driver->expression(driver_state, bindings, n->b, depth, false);
            if (tuple == flow_unknown) return (ResultFlow){0};
            TypeTermId fields[MAX_ARGS];
            if (!driver->tuple_binding(driver_state, tuple, n->a, fields)) return (ResultFlow){0};
            unsigned position = 0;
            uint64_t assigned = flow.assigned;
            for (Node *p = n->a->a; p; p = p->next, ++position) {
                Node *place = p->a;
                Token *name = place->token;
                if (place->kind == IDENT && is(name, "_")) continue;
                const FlowBinding *prior = place->kind == IDENT ? local_binding(bindings, name) : NULL;
                FlowBinding parameter;
                if (!prior && place->kind == IDENT && driver->parameter_storage &&
                    driver->parameter_storage(driver_state, name, &parameter)) prior = &parameter;
                if (place->kind != IDENT || (prior && !prior->writable) ||
                    (!prior && (function->explicit_locals || scope_parameter(function, name) >= 0 || global_atomic(function->module, name)))) {
                    driver->reject(name, "this tuple assignment target in principal inference");
                    return (ResultFlow){0};
                }
                unsigned item = fields[position];
                if (item == flow_unknown) return (ResultFlow){0};
                if (prior) {
                    if (!driver->store(driver_state, item, prior, name)) return (ResultFlow){0};
                    assigned |= output_bit(prior);
                } else {
                    FlowBinding *entry = count < INLINE_LOCALS ? &locals[count++] : allocate(sizeof(*entry));
                    *entry = (FlowBinding){.name = name, .type = driver->freeze(driver_state, item, name),
                                           .previous = bindings, .writable = !constant_name(name)};
                    bindings = entry;
                }
            }
            flow.assigned = assigned;
        } else if (n->kind == ASSIGN && n->bound && n->type && !n->name &&
                   n->a->kind == IDENT && n->mode != 3 && driver->fixed_binding) {
            Token *name = n->a->token;
            if (scope_parameter(function, name) >= 0 || local_binding(bindings, name) ||
                (!n->mode && function->explicit_locals)) {
                driver->reject(name, "this fixed local binding in principal inference");
                return (ResultFlow){0};
            }
            unsigned type = driver->fixed_binding(driver_state, bindings, n, depth, NULL);
            if (type == flow_unknown) return (ResultFlow){0};
            FlowBinding *entry = count < INLINE_LOCALS ? &locals[count++] : allocate(sizeof(*entry));
            *entry = (FlowBinding){.name = name, .type = type, .previous = bindings,
                                   .writable = n->mode != 1, .fixed = true};
            bindings = entry;
        } else if (n->kind == ASSIGN && !n->name && driver->fuel_binding &&
                   work_allowance_constructor(function->module, n->b)) {
            FlowBinding *entry = count < INLINE_LOCALS ? &locals[count++] : allocate(sizeof(*entry));
            if (!driver->fuel_binding(driver_state, bindings, n, depth, entry)) return (ResultFlow){0};
            bindings = entry;
        } else if (plain_binding(n)) {
            Token *name = n->a->token;
            const FlowBinding *prior = local_binding(bindings, name);
            FlowBinding parameter;
            if (!prior && !n->mode && driver->parameter_storage &&
                driver->parameter_storage(driver_state, name, &parameter)) prior = &parameter;
            if (n->mode == 0 && prior) {
                if (n->row_layout) error(name, "a layout annotation requires a new binding");
                if (!prior->writable) {
                    driver->reject(name, "assignment to this binding in principal inference");
                    return (ResultFlow){0};
                }
                if (n->type && (prior->fixed || !driver->redeclare ||
                               !driver->redeclare(driver_state, prior, n->type, name))) {
                    driver->reject(name, "reassignment changes the binding type in principal inference");
                    return (ResultFlow){0};
                }
                if (prior->fixed && driver->fixed_binding) {
                    if (driver->fixed_binding(driver_state, bindings, n, depth, prior) == flow_unknown)
                        return (ResultFlow){0};
                    continue;
                }
                unsigned type = driver->expression(driver_state, bindings, n->b, depth, true);
                if (type == flow_unknown || !driver->store(driver_state, type, prior, name))
                    return (ResultFlow){0};
                flow.assigned |= output_bit(prior);
                continue;
            }
            if (scope_parameter(function, name) >= 0 || prior || global_atomic(function->module, name) ||
                (!n->mode && function->explicit_locals)) {
                driver->reject(name, "this local binding in principal inference");
                return (ResultFlow){0};
            }
            bool view_literal = driver->view_initializer && n->type && view_list(n->type) &&
                !callable_view_rule(list_leaf(n->type)) && n->b->kind == ARRAY;
            unsigned type = view_literal ? driver->view_initializer(driver_state, bindings, n, depth) :
                driver->expression(driver_state, bindings, n->b, depth, true);
            if (type == flow_unknown) return (ResultFlow){0};
            if (n->type && !view_literal) {
                type = driver->annotation(driver_state, type, n->type, n->b, name);
                if (type == flow_unknown) return (ResultFlow){0};
            } else if (!view_literal) {
                type = driver->freeze(driver_state, type, name);
            }
            if (n->row_layout && driver->row_layout) driver->row_layout(driver_state, type, n->b, name);
            FlowBinding *entry = count < INLINE_LOCALS ? &locals[count++] : allocate(sizeof(*entry));
            *entry = (FlowBinding){.name = name, .type = type, .previous = bindings, .writable = !view_literal && (n->mode == 0 || n->mode == 2) && !constant_name(name),
                                    .constant = n->mode != 2 && (!n->type || n->type == I32) ? n->b : NULL,
                                   .text_readonly = n->type && !n->text_access};
            bindings = entry;
        } else if (((n->kind == ASSIGN && !n->mode && !n->type && !n->name && !n->bound) || n->kind == UPDATE) &&
                   (n->a->kind == INDEX || n->a->kind == FIELD || n->a->kind == DEREFERENCE) &&
                   driver->write_place) {
            if (!driver->write_place(driver_state, bindings, n, depth)) return (ResultFlow){0};
        } else if (n->kind == UPDATE && n->a->kind == IDENT) {
            const FlowBinding *prior = local_binding(bindings, n->a->token);
            FlowBinding parameter;
            if (!prior && driver->parameter_storage &&
                driver->parameter_storage(driver_state, n->a->token, &parameter)) prior = &parameter;
            if (!prior || !prior->writable) {
                driver->reject(n->a->token, "compound assignment to this binding in principal inference");
                return (ResultFlow){0};
            }
            if (prior->output && !(flow.assigned & output_bit(prior)))
                error(n->a->token, "named result '%s' may be uninitialized", n->a->token->text);
            if (!driver->update(driver_state, bindings, n, depth, prior->type)) return (ResultFlow){0};
        } else if (n->kind == MATCH && n->mode && driver->match_statement) {
            ResultFlow matched = driver->match_statement(driver_state, bindings, n, depth, loops);
            if (!matched.valid) return (ResultFlow){0};
            if (matched.returned) merge_result(driver, driver_state, &flow, matched.result, n->token);
            flow.complete = matched.complete;
            flow.assigned = matched.assigned;
        } else if (n->kind == ASSIGN && !n->mode && !n->type && !n->name && !n->bound && !n->row_layout &&
                   n->a->kind == IDENT && is(n->a->token, "_") && driver->discard) {
            if (!driver->discard(driver_state, bindings, n->b, depth, &flow.complete)) return (ResultFlow){0};
        } else if (n->kind == OBJECTIVE && driver->objective) {
            driver->objective(driver_state, bindings, n, depth);
        } else if (n->kind == EVAL && driver->evaluate) {
            if (!driver->evaluate(driver_state, bindings, n->a, depth, &flow.complete)) return (ResultFlow){0};
        } else if (n->kind == ASSERT && driver->predicate_clause) {
            driver->predicate_clause(driver_state, bindings, n, P_ASSERT, depth);
        } else if (n->kind == PRECHECK && driver->precheck) {
            ResultFlow checked = driver->precheck(driver_state, bindings, n, depth, loops);
            if (!checked.valid) return (ResultFlow){0};
            if (checked.returned) merge_result(driver, driver_state, &flow, checked.result, n->token);
            flow.complete = checked.complete;
            flow.assigned = checked.assigned;
        } else if ((n->kind == APPLY || n->kind == THREAD_SCOPE) && driver->apply_scope) {
            ResultFlow applied = driver->apply_scope(driver_state, bindings, n, depth, loops);
            if (!applied.valid) return (ResultFlow){0};
            if (applied.returned) merge_result(driver, driver_state, &flow, applied.result, n->token);
            flow.complete = applied.complete;
            flow.assigned = applied.assigned;
        } else if (n->kind == PARALLEL_LOOP && driver->parallel_scope) {
            ResultFlow parallel = driver->parallel_scope(driver_state, bindings, n, depth, loops);
            if (!parallel.valid) return (ResultFlow){0};
            if (parallel.returned) error(n->token, "cannot exit a parallel loop early");
            // A parallel loop may execute no iterations.
        } else if (n->kind == BECOME && driver->tail_result) {
            unsigned type = driver->tail_result(driver_state, bindings, n, depth);
            merge_result(driver, driver_state, &flow, type, n->token);
            flow.complete = true;
        } else if (n->kind == RETURN && (n->a || driver->bare_result)) {
            unsigned type = n->a ? (driver->return_result ? driver->return_result(driver_state, bindings, n, depth) :
                                                           driver->expression(driver_state, bindings, n->a, depth, false)) :
                                  driver->bare_result(driver_state, n->token);
            if (type == flow_unknown) return (ResultFlow){0};
            merge_result(driver, driver_state, &flow, type, n->token);
            flow.complete = true;
        } else if ((n->kind == CPU_DISPATCH && n->b->kind == BLOCK && driver->cpu_scope) ||
                   (n->kind == IF && n->mode && driver->comptime_branch)) {
            ResultFlow selected = n->kind == CPU_DISPATCH ? driver->cpu_scope(driver_state,bindings,n,depth,loops) :
                driver->comptime_branch(driver_state,bindings,n,depth,loops);
            if (!selected.valid) return (ResultFlow){0};
            if (selected.returned) merge_result(driver,driver_state,&flow,selected.result,n->token);
            flow.complete = selected.complete;
            flow.assigned = selected.assigned;
        } else if (principal_block(n) || n->kind == SELECTION_BLOCK || n->kind == ENCODING_BLOCK ||
                   (n->kind == CPU_DISPATCH && n->b->kind == BLOCK)) {
            Node *nested = n->kind == BLOCK ? n->a : n->kind == CPU_DISPATCH ? n->b->a : n->a->a;
            ResultFlow block = collect_flow(driver, driver_state, function, bindings, nested, depth + 1, loops);
            if (!block.valid) return (ResultFlow){0};
            if (block.returned) merge_result(driver, driver_state, &flow, block.result, n->token);
            flow.complete = block.complete;
            flow.assigned = block.assigned;
        } else if (n->kind == RELEASE) {
            // A register release changes physical placement, not the
            // lexical type. Concrete checking verifies pin lifetime.
        } else if (n->kind == UNSWITCH) {
            unsigned guard = driver->expression(driver_state, bindings, n->a, depth, false);
            if (guard == flow_unknown || !driver->test(driver_state, guard, n->token))
                return (ResultFlow){0};
            ResultFlow loop = collect_flow(driver, driver_state, function, bindings, n->b, depth + 1, loops);
            if (!loop.valid) return (ResultFlow){0};
            if (loop.returned) merge_result(driver, driver_state, &flow, loop.result, n->token);
            flow.complete = loop.complete;
            flow.assigned = loop.assigned;
        } else if (n->kind == EACH && (!n->a || driver->bind_iteration) &&
                   principal_block(n->d) && driver->iterate) {
            Token *name = n->name;
            if (scope_parameter(function, name) >= 0 || local_binding(bindings, name)) {
                driver->reject(name, "this iteration binding in principal inference");
                return (ResultFlow){0};
            }
            if (!loop_clauses(driver, driver_state, bindings, n, depth)) return (ResultFlow){0};
            unsigned item = driver->iterate(driver_state, bindings, n->b, n->a, depth);
            if (item == flow_unknown) return (ResultFlow){0};
            // Ranges, consumed generator expressions and reverse iterators
            // yield fresh lexical value bindings. Updating such a binding
            // constrains its existing type, not the range/cursor or source.
            bool copied = n->b->kind == RANGE || n->b->kind == GENERATOR ||
                          reverse_iterator_expression(n->b);
            FlowBinding entry = {.name = name, .type = item, .previous = bindings,
                .writable = copied && !function->parallel && !constant_name(name)};
            const FlowBinding *scope = driver->bind_iteration ? driver->bind_iteration(driver_state, bindings, item, n) :
                                            is(name, "_") ? bindings : &entry;
            ResultFlow loop = driver->loop_body ? driver->loop_body(driver_state, scope, n->d->a, depth + 1, loops + 1) :
                                                  collect_flow(driver, driver_state, function, scope, n->d->a, depth + 1, loops + 1);
            if (!loop.valid) return (ResultFlow){0};
            if (loop.returned) merge_result(driver, driver_state, &flow, loop.result, n->token);
        } else if ((n->kind == WHILE || n->kind == FOR) && n->b && principal_block(n->d)) {
            FlowBinding initial;
            const FlowBinding *loop_scope = bindings;
            if (n->a) {
                Node *setup = n->a;
                if (!plain_binding(setup) || setup->row_layout || (!setup->mode && function->explicit_locals) ||
                    scope_parameter(function, setup->a->token) >= 0 ||
                    local_binding(bindings, setup->a->token)) {
                    driver->reject(setup->token, "this counted-loop initializer in principal inference");
                    return (ResultFlow){0};
                }
                unsigned type = driver->expression(driver_state, bindings, setup->b, depth, true);
                if (type == flow_unknown) return (ResultFlow){0};
                Token *name = setup->a->token;
                type = setup->type ? driver->annotation(driver_state, type, setup->type, setup->b, name) :
                                     driver->freeze(driver_state, type, name);
                if (type == flow_unknown) return (ResultFlow){0};
                initial = (FlowBinding){.name = name, .type = type, .writable = setup->mode != 1, .previous = bindings};
                loop_scope = &initial;
            }
            if (!loop_clauses(driver, driver_state, loop_scope, n, depth)) return (ResultFlow){0};
            unsigned cond = driver->expression(driver_state, loop_scope, n->b, depth, false);
            if (cond == flow_unknown || !driver->test(driver_state, cond, n->b->token))
                return (ResultFlow){0};
            ResultFlow loop = driver->loop_body ? driver->loop_body(driver_state, loop_scope, n->d->a, depth + 1, loops + 1) :
                                                  collect_flow(driver, driver_state, function, loop_scope, n->d->a, depth + 1, loops + 1);
            if (!loop.valid) return (ResultFlow){0};
            if (loop.returned) merge_result(driver, driver_state, &flow, loop.result, n->token);
            if (n->c) {
                flow_set_outputs(driver, driver_state, flow.assigned);
                if (n->c->kind != ASSIGN && n->c->kind != UPDATE && n->c->kind != EVAL) return (ResultFlow){0};
                ResultFlow step = collect_flow(driver, driver_state, function, loop_scope, n->c, depth + 1, 0);
                if (!step.valid) return (ResultFlow){0};
            }
            // Ordinary loops may run zero times or exit through break.
            // A literal-true bounded loop with no normal escape has
            // only its explicit return paths or a typed bound failure.
            if (n->kind == WHILE && n->bound && loop.returned &&
                n->b->kind == LITERAL && is(n->b->token,"true")) {
                unsigned budget = 4096;
                if (!loop_has_normal_escape(n->d->a,0,&budget)) flow.complete = true;
            }
        } else if (loops && (n->kind == BREAK || n->kind == CONTINUE)) {
            flow.complete = true;
        } else if (n->kind == IF && !n->mode && principal_block(n->b) &&
                   (!n->c || n->c->kind == IF || principal_block(n->c))) {
            unsigned cond = driver->expression(driver_state, bindings, n->a, depth, false);
            if (cond == flow_unknown || !driver->test(driver_state, cond, n->a->token))
                return (ResultFlow){0};
            bool excluded = driver->excluded_condition && driver->excluded_condition(driver_state, bindings, n->a);
            ResultFlow yes = excluded ? (ResultFlow){.valid = true, .complete = true, .assigned = flow.assigned} :
                                       collect_flow(driver, driver_state, function, bindings, n->b->a, depth + 1, loops);
            if (!yes.valid) return (ResultFlow){0};
            flow_set_outputs(driver, driver_state, flow.assigned);
            ResultFlow no = n->c ? collect_flow(driver, driver_state, function, bindings,
                                                  n->c->kind == IF ? n->c : n->c->a, depth + 1, loops) :
                                   (ResultFlow){.valid = true, .assigned = flow.assigned};
            if (!no.valid) return (ResultFlow){0};
            if (yes.returned) merge_result(driver, driver_state, &flow, yes.result, n->b->token);
            if (no.returned) merge_result(driver, driver_state, &flow, no.result, n->c->token);
            flow.complete = yes.complete && no.complete;
            flow.assigned = named_output_join(yes.assigned, no.assigned, yes.complete, no.complete);
        } else {
            driver->reject(n->token, "this body in principal inference");
            return (ResultFlow){0};
        }
    }
    flow_set_outputs(driver, driver_state, flow.assigned);
    return flow;
}

typedef struct PrincipalFuelUse {
    const FlowBinding *binding;
    const struct PrincipalFuelUse *outer;
} PrincipalFuelUse;

typedef struct {
    Inference *inference;
    PrincipalScope scope;
    const FlowLabelScope *labels;
    const PrincipalFuelUse *fuel_uses;
} SymbolicDriver;

static unsigned symbolic_expression(void *state, const FlowBinding *locals, Node *n, unsigned depth, bool binding) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    if (binding && n->kind == GENERATOR)
        return principal_generator(s->inference, &scope, n, depth + 1, true);
    if (binding && n->kind == CALL && n->a->kind == IDENT) {
        Token *name = n->a->token;
        Module *module = scope.function->module;
        Record *owner = find_record(module, name);
        if (owner) {
            // Only records with a direct pool member need their nonmovable
            // owner layout completed here.
            bool has_pool = owner->pool != NULL;
            for (int j = 0; !has_pool && j < owner->count; ++j) has_pool = pool_layout(owner->fields[j].type) != NULL;
            if (has_pool) value_slots(owner->type);
            if (owner->pool && owner->pool->owner) {
                if (n->b) error(name, "pool fields start empty");
                if (private_name(owner->name) && owner->module != module) error(name, "private pool owner");
                return type_atom(s->inference->solver, owner->type, name);
            }
        } else if (!resolve(module, name) && !local_binding(locals, name) &&
                   scope_parameter(scope.function, name) < 0) {
            Record *node = NULL;
            if (is(name, "pool") && n->b && !n->b->name && !n->b->next && n->b->a->kind == IDENT) {
                node = find_record(module, n->b->a->token);
                if (node && !node->links) error(name, "a node pool requires a type with reciprocal links");
                if (node && private_name(node->name) && node->module != module) error(name, "private node type");
            }
            if (node || (is(name, "arena") && !n->b))
                return type_atom(s->inference->solver, pool_type(s->inference->program, name, node), name);
        }
    }
    return expression_type(s->inference, &scope, n, depth + 1);
}

typedef struct {
    unsigned count, supplied, from_spread;
} PrincipalOutput;

static void principal_output_item(Inference *s, PrincipalOutput *output, TypeTermId term, Token *name,
                                   Token *site, Module *module, bool spread) {
    if (!name) {
        if (output->count == MAX_ARGS) error(site, "too many arguments after spreading");
        ++output->count;
        const TypeTerm *value = type_term(s->solver, term);
        if (value->kind == ATOM_SHAPE && value->atom == NEVER)
            error(site, "outcome has no success value");
        type_require_printable(s->solver, term, module, site);
        return;
    }
    unsigned bit = is(name, "sep") ? 1u : is(name, "end") ? 2u : 0;
    if (!bit) error(site, "unknown print option, use sep or end");
    if ((output->supplied & bit) && !(output->from_spread & bit)) error(site, "duplicate print option");
    output->supplied |= bit;
    if (spread) output->from_spread |= bit;
    else output->from_spread &= ~bit;
    type_require_subtype(s->solver, term, type_atom(s->solver, STR, site), site);
}

static bool principal_output_arguments(Inference *s, const TypeTermId *args, const TypeCallArgument *metadata,
                                       unsigned count, Module *module) {
    PrincipalOutput output = {0};
    for (unsigned j = 0; j < count; ++j) {
        TypeCallArgument arg = metadata[j];
        if (!arg.spread) {
            principal_output_item(s, &output, args[j], arg.name, arg.site, module, arg.named_spread);
            continue;
        }
        TypeTermId fields[MAX_ARGS];
        Token *names[MAX_ARGS];
        unsigned items;
        if (!project_tuple_spread(s, args[j], arg.site, fields, names, &items)) {
            const TypeTerm *source = type_term(s->solver, args[j]);
            if (s->concrete || source->kind == LIST_SHAPE || type_single_atom(s->solver, args[j]))
                error(arg.site, "a list or slice can spread only into a typed rest parameter");
            return false;
        }
        for (unsigned k = 0; k < items; ++k)
            principal_output_item(s, &output, fields[k], names[k], arg.site, module, names[k] != NULL);
    }
    return true;
}

static unsigned principal_output_call(Inference *inference, const PrincipalScope *scope, Node *n, unsigned depth) {
    const Binding *provider=principal_io_binding(inference,scope);
    if (provider) {
        Token *name=n->kind == METHOD ? n->name : n->a->token;
        TypeTermId returned=principal_io_provider_call(inference,scope,provider,n,name,depth+1);
        TypeTermId result=type_atom(inference->solver,VOID,name);
        type_require_subtype(inference->solver,returned,result,name);
        return result;
    }
    TypeTermId args[MAX_ARGS];
    TypeCallArgument metadata[MAX_ARGS];
    unsigned count = application_arguments(inference, scope, n, args, metadata, depth);
    bool deferred = false;
    for (unsigned j = 0; j < count; ++j) deferred |= metadata[j].spread;
    if (!deferred) {
        (void)principal_output_arguments(inference, args, metadata, count, scope->function->module);
    } else {
        TypeTermId result = type_atom(inference->solver, VOID, n->token);
        TypeTermId arrow = type_function(inference->solver, NULL, 0, result, scope->effects, n->token);
        PrincipalCallable *entry = allocate(sizeof(*entry));
        *entry = (PrincipalCallable){.arrow = arrow, .output = true, .output_scope = scope->function->module, .next = inference->callables};
        inference->callables = entry;
        TypeTermId call = type_function_application(inference->solver, args, metadata, count, result, scope->effects, n->token);
        type_require_subtype(inference->solver, arrow, call, n->token);
    }
    if (!provider_unknown(inference, scope, IO_SLOT))
        system_request(inference, scope, EFFECT_WRITE, 1u << E_WRITE, 0);
    return type_atom(inference->solver, VOID, n->token);
}

static bool principal_track(const PrincipalScope *scope, Node *n) {
    if (n->kind != METHOD || !is(n->name, "track") || n->a->kind != IDENT ||
        !is(n->a->token, "sim") || scope_parameter(scope->function, n->a->token) >= 0 ||
        local_binding(scope->locals, n->a->token)) return false;
    for (Import *import = scope->function->module->imports; import; import = import->next)
        if (is(import->alias, "sim")) return false;
    return true;
}

static Node *principal_observation_argument(Node *n, const char *name) {
    Node *arg = n->b;
    if (!arg || arg->next || arg->name || arg->a->kind == SPREAD)
        error(n->token, "%s expects one positional argument", name);
    return arg->a;
}

/* Projection expressions are checked in an isolated pure effect row.
 * They never contribute to an ordinary function's runtime effects;
 * the concrete coverage pass additionally proves totality and layout. */
static void symbolic_observation(void *state, const FlowBinding *locals, Node *n, unsigned depth) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    scope.contract = P_ASSERT;
    scope.effects = type_effect_row(solver, n->token);
    type_effect_limit(solver, scope.effects, 0, n->token);
    type_reason_limit(solver, scope.effects, 0, n->token);
    if (n->kind == METHOD) {
        Node *value = principal_observation_argument(n, "sim.track");
        TypeTermId term = expression_type(s->inference, &scope, value, depth + 1);
        type_require_value(solver, term, VALUE_OBSERVABLE, value->token);
        return;
    }
    Node *target = n->a;
    if (target->kind == CALL && target->a->kind == IDENT &&
        (is(target->a->token, "min") || is(target->a->token, "max")))
        target = principal_observation_argument(target, target->a->token->text);
    TypeTermId measured = expression_type(s->inference, &scope, target, depth + 1);
    type_require_value(solver, measured, VALUE_OBJECTIVE, target->token);
    if (n->b) {
        TypeTermId key = expression_type(s->inference, &scope, n->b, depth + 1);
        type_require_value(solver, key, VALUE_OBSERVATION_KEY, n->b->token);
    }
    if (n->c) {
        TypeTermId limit = expression_type(s->inference, &scope, n->c, depth + 1);
        type_require_storage(solver, limit, measured, n->c->token, STORE_CONVERTIBLE);
    }
}

static bool symbolic_evaluate(void *state, const FlowBinding *locals, Node *n, unsigned depth, bool *complete) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    scope.statement = n;
    if (principal_track(&scope, n)) {
        symbolic_observation(state, locals, n, depth);
        *complete = false;
        return true;
    }
    TypeTermId term = expression_type(s->inference, &scope, n, depth + 1);
    const TypeTerm *shape = type_term(s->inference->solver, term);
    *complete = shape->kind == ATOM_SHAPE && shape->atom == NEVER;
    return true;
}

static bool symbolic_discard(void *state, const FlowBinding *locals, Node *n, unsigned depth, bool *complete) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    TypeTermId term = expression_type(s->inference, &scope, n, depth + 1);
    TypeSolver *solver = s->inference->solver;
    const TypeTerm *shape = type_term(solver, term);
    *complete = shape->kind == ATOM_SHAPE && shape->atom == NEVER;
    type_require_value(solver, term, VALUE_DISCARDABLE, n->token);
    return true;
}

static void symbolic_row_layout(void *state, unsigned value, Node *initializer, Token *site) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    type_require_value(solver, value, VALUE_ROW_LAYOUT, site);
    // A literal/comprehension is constructed directly in the selected
    // layout. Other initializers may allocate while converting a packet.
    if (initializer->kind != ARRAY && initializer->kind != COMPREHENSION) {
        type_effect_add(solver, s->scope.effects, 1u << EFFECT_ALLOC, true);
        type_reason_defer(solver, s->scope.effects, 1u << E_MEMORY);
    }
}

static bool symbolic_tuple_binding(void *state, unsigned tuple, Node *target, TypeTermId *fields) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    unsigned count = 0;
    for (Node *part = target->a; part; part = part->next) {
        if (count == MAX_ARGS) error(part->token, "too many tuple bindings");
        if (part->name) error(part->token, "expected a name or '_' in tuple pattern");
        if (part->a->kind == IDENT && !is(part->a->token, "_"))
            for (Node *prior = target->a; prior != part; prior = prior->next)
                if (prior->a->kind == IDENT && is(part->a->token, prior->a->token->text))
                    error(part->token, "overlapping tuple assignment");
        fields[count++] = type_variable(solver, part->token);
    }
    TypeTermId shape = type_tuple_shape(solver, fields, count, target->token);
    type_require_subtype(solver, tuple, shape, target->token);
    return true;
}

static unsigned symbolic_iterate(void *state, const FlowBinding *bindings, Node *source, Node *extra, unsigned depth) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = bindings;
    if (source->kind == GENERATOR) {
        TypeSolver *solver = s->inference->solver;
        TypeTermId generator = principal_generator(s->inference, &scope, source, depth + 1, true);
        TypeTermId item = type_variable(solver, source->token);
        TypeTermId required = type_iterable_shape(solver, item, scope.effects, false, source->token);
        type_require_subtype(solver, generator, required, source->token);
        return item;
    }
    return principal_element(s->inference, &scope, source, extra, depth);
}

static const FlowBinding *symbolic_bind_iteration(void *state, const FlowBinding *bindings, unsigned item, Node *loop) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = bindings;
    bool write_value = false;
    if (dictionary_items(loop->b, loop->a) && loop->b->a->kind == IDENT) {
        const FlowBinding *owner = local_binding(bindings, loop->b->a->token);
        write_value = owner && owner->writable && !owner->table_value;
    }
    bool copied = !scope.function->parallel &&
                  (loop->b->kind == RANGE || loop->b->kind == GENERATOR || reverse_iterator_expression(loop->b));
    TypeTermId iteration_source = 0;
    if (!scope.function->parallel && loop->b->kind == IDENT) {
        const FlowBinding *owner = local_binding(bindings, loop->b->token);
        int parameter = scope_parameter(scope.function, loop->b->token);
        if (owner || parameter >= 0) {
            TypeTermId source = owner ? owner->type : scope.parameters[parameter];
            const TypeTerm *shape = type_term(s->inference->solver, source);
            // Mere read iteration must never force a structural callable
            // or other open list to materialize a concrete layout.
            Type concrete = (shape->kind == ATOM_SHAPE || shape->kind == TEXT_CAPACITY_SHAPE) ?
                shape->atom : UNKNOWN;
            bool read_only_text = owner ? owner->text_readonly :
                (string(scope.function->params[parameter].type) && !scope.function->params[parameter].text_access);
            if (shape->kind == GENERATOR_SHAPE) copied = true;
            else if (!loop->a && principal_writable_root(&scope, loop->b) &&
                (shape->kind == LIST_SHAPE || type_plain_list(concrete) ||
                 (!read_only_text && ((string(concrete) && !text_view_type(concrete)) ||
                                      (!concrete && shape->kind == VARIABLE_SHAPE)))))
                iteration_source = source + 1;
        }
    }
    return principal_iteration_bindings(s->inference, &scope, item, loop->name, loop->a,
                                        write_value, copied, iteration_source);
}

static bool symbolic_loop_bound(void *state, const FlowBinding *bindings, Node *n, unsigned depth) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = bindings;
    TypeSolver *solver = s->inference->solver;
    unsigned bound = expression_type(s->inference, &scope, n, depth + 1);
    type_require_subtype(solver, bound, type_atom(solver, I64, n->token), n->token);
    type_effect_add(solver, scope.effects, 0, true);
    return true;
}

static const DimensionExpression *dimension_expression(const PrincipalScope *scope, Node *n, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) error(n->token, "principal size nesting limit reached");
    DimensionExpression *value = allocate(sizeof(*value));
    value->site = n->token;
    if (n->kind == IDENT && scope->formals) {
        uint64_t mask = scope->dimensions;
        while (mask) {
            unsigned index = (unsigned)__builtin_ctzll(mask);
            mask &= mask - 1;
            if (!is(n->token, scope->function->scheme->formals[index].name->text)) continue;
            value->kind = DIMENSION_FORMAL;
            value->formal = scope->formals[index];
            return value;
        }
    }
    if (n->kind == IDENT) {
        const FlowBinding *local = local_binding(scope->locals, n->token);
        if (local && local->constant && !local->writable) {
            PrincipalScope declaration = *scope;
            declaration.locals = local->previous;
            return dimension_expression(&declaration, local->constant, depth + 1);
        }
    }
    if (n->kind == LITERAL && n->token->kind == NUMBER && !n->name) {
        Literal number = parse_literal(n, UNKNOWN, UNKNOWN);
        if (number.type != I32) unsupported(n->token, "this integer width in principal fixed size inference");
        value->kind = DIMENSION_LITERAL;
        value->bits = number.bits;
        return value;
    }
    if (builtin_named(scope->function, scope->locals, n, "floordiv")) {
        Node *a = n->b, *b = a ? a->next : NULL;
        if (!b || b->next || a->name || b->name || a->mode || b->mode)
            unsupported(n->token, "these compile-time floor division arguments");
        value->kind = DIMENSION_BINARY;
        value->op = FLOOR_DIV;
        value->left = dimension_expression(scope, a->a, depth + 1);
        value->right = dimension_expression(scope, b->a, depth + 1);
        return value;
    }
    if ((n->kind == UNARY && (n->mode == POS || n->mode == NEG)) ||
        (n->kind == BINARY && (n->mode == ADD || n->mode == SUB || n->mode == MUL ||
                              n->mode == FLOOR_DIV || n->mode == MOD))) {
        value->kind = n->kind == BINARY ? DIMENSION_BINARY : DIMENSION_UNARY;
        value->op = n->mode;
        value->left = dimension_expression(scope, n->a, depth + 1);
        if (n->kind == BINARY) value->right = dimension_expression(scope, n->b, depth + 1);
        return value;
    }
    unsupported(n->token, "this compile-time expression in principal fixed size inference");
}

static TypeTermId fixed_dimension(TypeSolver *solver, const PrincipalScope *scope, Node *bound) {
    const DimensionExpression *expr = dimension_expression(scope, bound, 0);
    if (expr->kind == DIMENSION_FORMAL) return expr->formal;
    if (expr->kind == DIMENSION_LITERAL)
        return type_size(solver, (uint32_t)expr->bits, bound->token);
    return type_computed_size(solver, expr, bound->token);
}

static unsigned symbolic_fixed_binding(void *state, const FlowBinding *locals, Node *n, unsigned depth,
                                       const FlowBinding *prior) {
    SymbolicDriver *driver = state;
    Inference *s = driver->inference;
    TypeSolver *solver = s->solver;
    PrincipalScope scope = driver->scope;
    scope.locals = locals;
    Token *site = n->a->token;
    Node *initial = n->b;
    TypeTermId storage, dimension;
    bool empty = initial->kind == ARRAY && initial->mode == ARRAY_ZERO;
    bool zero = empty || (initial->kind == LITERAL && initial->token->kind == NUMBER &&
                          !strcmp(initial->token->text, "0"));
    if (prior) {
        storage = prior->type;
        dimension = type_arguments_of(type_term(solver, storage))[0];
    } else {
        dimension = fixed_dimension(solver, &scope, n->bound);
        if (n->row_layout && !row_record(n->type)) {
            if (open_type(n->type)) unsupported(site, "this generic fixed row layout in principal inference");
            error(site, "a layout annotation requires a list of records or tuples");
        }
        if (string(n->type)) {
            if (n->text_access == TEXT_GROW) error(site, "a fixed string cannot grow");
            storage = type_fixed_text(solver, n->type, dimension, site);
        } else {
            TypeTermId layout;
            if (scope.formals && generic_variable(n->type, scope.function->scheme->count))
                layout = generic_layout(solver, n->type, scope.formals, site);
            else if (type_plain_list(n->type))
                layout = concrete_shape(s, n->type, scope.function->module, site, depth + 1);
            else unsupported(site, "this fixed local layout in principal inference");
            storage = zero ? type_fixed_record_list(solver, layout, dimension, site) :
                             type_fixed_list(solver, layout, dimension, site);
        }
    }
    const TypeTerm *target = type_term(solver, storage);
    if (target->kind == TEXT_CAPACITY_SHAPE) {
        if (empty) return storage;
    } else if (target->kind == LIST_SHAPE && target->count) {
        TypeTermId item = target->result;
        if (zero) {
            if (prior) (void)type_fixed_record_list(solver, storage, dimension, site);
            return storage;
        }
        if (initial->kind == ARRAY) {
            uint32_t count = 0;
            for (Node *value = initial->a; value; value = value->next) {
                TypeTermId actual = expression_type(s, &scope, value, depth + 1);
                type_require_subtype(solver, actual, item, value->token);
                ++count;
            }
            TypeTermId actual = type_size(solver, count, initial->token);
            type_require_subtype(solver, actual, dimension, initial->token);
            type_require_subtype(solver, dimension, actual, initial->token);
            return storage;
        }
    } else fatal("invalid fixed binding storage");
    TypeTermId source = expression_type(s, &scope, initial, depth + 1);
    TypeTermId guard = type_fixed_initializer(solver, storage, scope.effects, site);
    type_require_subtype(solver, source, guard, initial->token);
    return storage;
}

/* Resolve an implicit receiver field only at its write site. Ordinary
 * methods have a local receiver, unlike explicit read-only members and
 * linear/view receivers. Avoid imposing writable rights on unrelated fields
 * of methods that only observe their receiver. */
static bool symbolic_receiver_storage(SymbolicDriver *driver, Token *site, FlowBinding *binding) {
    PrincipalScope *scope = &driver->scope;
    Function *f = scope->function;
    Field *field = ordinary_receiver_field(f, site);
    if (!field) return false;
    bool writable = !constant_name(field->name);
    TypeSolver *solver = driver->inference->solver;
    unsigned storage;
    if (field->shape) {
        // Fixed storage must carry its dimension as a term, not a fresh
        // unconstrained field variable. For a generic receiver, the
        // instantiated projection already contains the precise dimension
        // and element constraints, including any renamed formal.
        const TypeTerm *receiver = type_term(solver, scope->parameters[0]);
        if (receiver->kind == APPLICATION_SHAPE) receiver = type_term(solver, receiver->result);
        bool found = false;
        storage = 0;
        if (receiver->kind == RECORD_SHAPE)
            for (unsigned j = 0; j < receiver->count; ++j) {
                const TypeTerm *member = type_term(solver, type_arguments_of(receiver)[j]);
                if (member->kind != FIELD_SHAPE || !is(site, member->field->text)) continue;
                storage = member->result;
                found = true;
                break;
            }
        if (!found) {
            if (field->shape & SHAPE_VARIABLE || open_type(field->type))
                unsupported(site, "this unresolved fixed receiver field in principal inference");
            TypeTermId dimension = type_size(solver, field->shape, site);
            if (string(field->type)) storage = type_fixed_text(solver, field->type, dimension, site);
            else {
                TypeTermId layout = concrete_shape(driver->inference, field->type, f->module, site, 1);
                storage = type_fixed_record_list(solver, layout, dimension, site);
            }
        }
        const TypeTerm *shape = type_term(solver, storage);
        if (shape->kind != TEXT_CAPACITY_SHAPE && !(shape->kind == LIST_SHAPE && shape->count))
            unsupported(site, "this unresolved fixed receiver field in principal inference");
    } else storage = type_variable(solver, site);
    unsigned access = type_field(solver, field->name, f->module, storage, writable);
    type_require_subtype(solver, scope->parameters[0], access, site);
    *binding = (FlowBinding){.name = field->name, .type = storage, .writable = writable,
                             .fixed = field->shape != 0};
    return true;
}

/* Ordinary value parameters have lexical storage of their instantiated
 * argument type. Assignment constrains that same storage rather than
 * declaring a fresh local or silently switching to the concrete join. */
static bool symbolic_parameter_storage(void *state, Token *site, FlowBinding *binding) {
    SymbolicDriver *driver = state;
    PrincipalScope *scope = &driver->scope;
    Function *f = scope->function;
    int at = scope_parameter(f, site);
    if (at < 0) return symbolic_receiver_storage(driver, site, binding);
    if (at >= f->count - f->captures) return false;
    Param *parameter = &f->params[at];
    if (parameter->atomic || parameter->reference || parameter->captured || parameter->rest != FIXED_PARAMETER ||
        constant_name(parameter->name) || (f->parallel && parameter->name != f->parallel->output) ||
        (!at && instance_method(f) && !updates_receiver(f)) || view_list(parameter->type) ||
        text_view_type(parameter->type)) return false;
    *binding = (FlowBinding){.name = parameter->name, .type = scope->parameters[at],
                             .writable = true, .fixed = parameter->shape != 0};
    return true;
}

// A newly constructed collection may use the fixed destination's
// representation as its literal context. This does not change the
// representation of a previously inferred mutable binding.
static void contextual_collection_store(TypeSolver *solver, TypeTermId src, TypeTermId storage,
                                        Token *site, TypeStoreKind kind) {
    const TypeTerm *value = type_term(solver, src), *target = type_term(solver, storage);
    if (value->fresh &&
        ((value->kind == LIST_SHAPE && (target->kind == LIST_SHAPE ||
                                        (target->kind == ATOM_SHAPE && type_plain_list(target->atom)))) ||
         (value->kind == TABLE_SHAPE && (target->kind == TABLE_SHAPE ||
                                         (target->kind == ATOM_SHAPE && table_type(target->atom))))))
        type_require_subtype(solver, src, storage, site);
    else type_require_storage(solver, src, storage, site, kind);
}

/* A refinement store fixes the declared nominal type and leaves a
 * predicate obligation, exactly like the implicit conversion at a call
 * boundary. It must not widen the binding to its base representation.
 * The range/refinement verifier still proves the predicate at this site. */
static bool symbolic_refinement_store(TypeSolver *solver, TypeTermId src, TypeTermId storage,
                                      EffectRowId effects, Token *site) {
    const TypeTerm *target = type_term(solver, storage);
    Record *r = target->kind == ATOM_SHAPE ? record(target->atom) : NULL;
    if (!r || !r->refinement || r->distinct) return false;
    TypeTermId guard = type_refinement_guard(solver, storage, effects, site);
    type_require_subtype(solver, src, guard, site);
    return true;
}

static bool symbolic_store(void *state, unsigned src, const FlowBinding *storage, Token *site) {
    SymbolicDriver *s = state;
    if (storage->table_value || storage->iteration_source)
        type_effect_add(s->inference->solver, s->scope.effects, 0, true);
    TypeSolver *solver = s->inference->solver;
    if (storage->iteration_source)
        (void)type_iteration_write_operation(solver, storage->iteration_source - 1, s->scope.effects, s->scope.function->module, site);
    quantity_conversion_effect(solver, src, storage->type, s->scope.effects);
    if (symbolic_refinement_store(solver, src, storage->type, s->scope.effects, site)) return true;
    const TypeTerm *type = type_term(solver, storage->type);
    if (type->kind == TEXT_CAPACITY_SHAPE || (type->kind == LIST_SHAPE && type->count)) {
        TypeTermId guard = type_fixed_initializer(solver, storage->type, s->scope.effects, site);
        type_require_subtype(solver, src, guard, site);
    } else if (type->kind == FUNCTION_SHAPE || (type->kind == LIST_SHAPE &&
               type_term(solver, type->result)->kind == FUNCTION_SHAPE))
        type_require_subtype(solver, src, storage->type, site);
    else contextual_collection_store(solver, src, storage->type, site, STORE_ASSIGN);
    return true;
}

static bool symbolic_update(void *state, const FlowBinding *locals, Node *n, unsigned depth, unsigned storage) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    const FlowBinding *binding = local_binding(locals, n->a->token);
    if (binding && binding->iteration_source) {
        (void)type_iteration_write_operation(s->inference->solver, binding->iteration_source - 1, scope.effects,
                                             scope.function->module, n->token);
        type_effect_add(s->inference->solver, scope.effects, 0, true);
    }
    const TypeTerm *target = type_term(s->inference->solver, storage);
    if (target->kind == TEXT_CAPACITY_SHAPE || (target->kind == LIST_SHAPE && target->count))
        error(n->token, "a fixed collection cannot change size");
    unsigned right = n->b ? expression_type(s->inference, &scope, n->b, depth + 1) : storage;
    unsigned result = symbolic_operation(s->inference, &scope, n->mode, storage, right, true, n->token);
    if (!symbolic_refinement_store(s->inference->solver, result, storage, scope.effects, n->a->token))
        type_require_store(s->inference->solver, result, storage, n->a->token);
    return true;
}

static TypeTermId symbolic_place(Inference *inference, const PrincipalScope *scope, Node *n, unsigned depth, bool property_write) {
    TypeSolver *s = inference->solver;
    if (depth >= PRINCIPAL_DEPTH) error(n->token, "principal writable place nesting limit reached");
    unsigned storage = type_variable(s, n->token);
    unsigned access, receiver;
    if (n->kind == DEREFERENCE) {
        receiver = expression_type(inference, scope, n->a, depth + 1);
        access = type_deref_shape(s, storage, true, n->token);
    } else if (n->kind == FIELD && n->a->kind == DEREFERENCE) {
        receiver = expression_type(inference, scope, n->a->a, depth + 1);
        access = type_pointer_field(s, n->name, scope->function->module, storage, true);
    } else if (n->kind == FIELD) {
        receiver = indirect_field(n->a) ? symbolic_place(inference, scope, n->a, depth + 1, false) :
                                          expression_type(inference, scope, n->a, depth + 1);
        access = property_write ? type_member_write(s,n->name,scope->function->module,storage,scope->effects) :
                                  type_field(s, n->name, scope->function->module, storage, true);
    } else {
        if (n->b->next) unsupported(n->token, "this multi-index assignment in principal inference");
        unsigned index = expression_type(inference, scope, n->b, depth + 1);
        receiver = expression_type(inference, scope, n->a, depth + 1);
        access = type_index_shape(s, index, storage, true, false, scope->effects, n->token);
    }
    type_require_subtype(s, receiver, access, n->token);
    return storage;
}

static bool none_literal(Node *n) {
    return n && n->kind == LITERAL && is(n->token, "none");
}

/* Storage writes supply a concrete expected representation. Preserve the
 * nullable-node interpretation of literal none (including a conditional
 * arm) until the field or pointer constraint has resolved that type. */
static unsigned symbolic_storage_value(Inference *s, const PrincipalScope *scope, Node *n,
                                       unsigned storage, unsigned depth) {
    Node *other = NULL;
    if (none_literal(n))
        return type_nullable_choice(s->solver, type_atom(s->solver, NEVER, n->token), storage,
                                    scope->effects, scope->function->module, n->token);
    if (n->kind == CONDITIONAL && (none_literal(n->a) || none_literal(n->c))) {
        unsigned condition = expression_type(s, scope, n->b, depth + 1);
        type_require_subtype(s->solver, condition, type_boolean(), n->b->token);
        other = none_literal(n->a) ? n->c : n->a;
        unsigned success = none_literal(other) ? type_atom(s->solver, NEVER, other->token) :
                                                 expression_type(s, scope, other, depth + 1);
        return type_nullable_choice(s->solver, success, storage, scope->effects, scope->function->module, n->token);
    }
    return expression_type(s, scope, n, depth + 1);
}

static bool symbolic_write_place_mode(void *state, const FlowBinding *locals, Node *n, unsigned depth, bool streaming) {
    SymbolicDriver *s = state;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    Node *root = n->a;
    if (n->a->kind == INDEX && !streaming && principal_queue(s->inference, &scope, n->a->a) && n->a->b && !n->a->b->next) {
        TypeSolver *solver = s->inference->solver;
        Token *site = n->a->token;
        TypeTermId at = expression_type(s->inference, &scope, n->a->b, depth + 1);
        type_require_storage(solver, at, type_atom(solver, I64, site), site, STORE_CONVERTIBLE);
        TypeTermId item = type_atom(solver, principal_list_item(s->inference, &scope, n->a->a), site);
        TypeTermId value = n->b ? expression_type(s->inference, &scope, n->b, depth + 1) : item;
        if (n->kind == UPDATE) value = symbolic_operation(s->inference, &scope, n->mode, item, value, true, n->token);
        type_require_storage(solver, value, item, n->token, STORE_CONVERTIBLE);
        type_effect_add(solver, scope.effects, 0, true);
        return true;
    }
    while (root->kind == INDEX || root->kind == FIELD) root = root->a;
    if (root->kind == IDENT) {
        const FlowBinding *local = local_binding(locals, root->token);
        if (local && local->table_value)
            unsupported(root->token, "this nested write into an iterated dictionary value in principal inference");
        if (local && local->iteration_source)
            (void)type_iteration_write_operation(s->inference->solver, local->iteration_source - 1, scope.effects,
                                                 scope.function->module, n->token);
        FlowBinding receiver_field;
        bool implicit_field = !local && scope_parameter(scope.function, root->token) < 0 &&
                              symbolic_receiver_storage(s, root->token, &receiver_field);
        if ((local && !local->writable) || (implicit_field && !receiver_field.writable) ||
            (!local && scope_parameter(scope.function, root->token) < 0 && !implicit_field))
            unsupported(root->token, root != n->a && n->a->kind == INDEX ?
                "this indexed assignment target in principal inference" : "this immutable place in principal inference");
    } else if (root->kind != DEREFERENCE) {
        unsupported(root->token, "this writable place in principal inference");
    }
    TypeSolver *solver = s->inference->solver;
    if (n->a->kind == INDEX) {
        Node *place = n->a;
        unsigned receiver = expression_type(s->inference, &scope, place->a, depth + 1);
        if (streaming) {
            if (place->b->next) error(place->token, "stream requires exactly one index");
            (void)type_stream_operation(solver, receiver, scope.function->module, n->token);
        }
        TypeTermId indices[MAX_ARGS];
        unsigned count = 0;
        for (Node *index = place->b; index; index = index->next) {
            if (count == MAX_ARGS - 2) error(index->token, "too many indices");
            indices[count++] = expression_type(s->inference, &scope, index, depth + 1);
        }
        unsigned value;
        if (n->kind == UPDATE) {
            unsigned old = type_variable(solver, place->token);
            unsigned access = type_index_shape_many(solver, indices, count, old, false, false,
                                                    scope.effects, scope.function->module, place->token);
            type_require_subtype(solver, receiver, access, place->token);
            unsigned right = n->b ? expression_type(s->inference, &scope, n->b, depth + 1) : old;
            value = symbolic_operation(s->inference, &scope, n->mode, old, right, true, n->token);
        } else value = expression_type(s->inference, &scope, n->b, depth + 1);
        unsigned result = type_variable(solver, place->token);
        unsigned access = type_index_write_shape(solver, indices, count, value, result, scope.effects,
                                                  scope.function->module, place->token);
        type_require_subtype(solver, receiver, access, place->token);
        type_effect_add(solver, scope.effects, 0, true);
        return true;
    }
    unsigned storage = symbolic_place(s->inference, &scope, n->a, depth + 1, n->kind == ASSIGN);
    unsigned value = n->b ? (n->kind == ASSIGN ? symbolic_storage_value(s->inference, &scope, n->b, storage, depth) :
                                                expression_type(s->inference, &scope, n->b, depth + 1)) : storage;
    if (n->kind == UPDATE)
        value = symbolic_operation(s->inference, &scope, n->mode, storage, value, true, n->token);
    contextual_collection_store(solver, value, storage, n->token, STORE_ELEMENT);
    type_effect_add(solver, scope.effects, 0, true);
    return true;
}

static bool symbolic_write_place(void *state, const FlowBinding *locals, Node *n, unsigned depth) {
    return symbolic_write_place_mode(state, locals, n, depth, false);
}

static unsigned principal_stream_store(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    Node *arg = n->b;
    if (!arg || !arg->next || arg->next->next || arg->name || arg->next->name ||
        arg->mode || arg->next->mode || arg->a->kind != INDEX)
        error(n->token, "stream(xs[i], x) requires an indexed destination and a value");
    if (scope->contract) error(n->token, "contract requires a pure expression");
    Node store = {.kind = ASSIGN, .token = n->token, .a = arg->a, .b = arg->next->a};
    SymbolicDriver driver = {.inference = s, .scope = *scope};
    (void)symbolic_write_place_mode(&driver, scope->locals, &store, depth, true);
    return type_atom(s->solver, VOID, n->token);
}

static TypeTermId symbolic_declared_shape(SymbolicDriver *s, Type declared, Token *site) {
    Inference *inference = s->inference;
    PrincipalScope *scope = &s->scope;
    if (scope->formals && generic_variable(declared, scope->function->scheme->count))
        return generic_layout(inference->solver, declared, scope->formals, site);
    if (scope->formals && open_type(declared))
        return generic_application(inference, declared, scope->formals, scope->function->module, site, 0);
    if (callable_view_rule(list_leaf(declared)))
        return concrete_shape(inference, declared, scope->function->module, site, 0);
    return type_atom(inference->solver, declared, site);
}

static unsigned symbolic_annotation(void *state, unsigned src, Type declared, Node *initializer, Token *site) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    unsigned storage = symbolic_declared_shape(s, declared, site);
    if (s->inference->program->continuation && initializer->kind == CALL && initializer->a &&
        (initializer->a->kind == IDENT || initializer->a->kind == METHOD) &&
        (unqualified(declared) == BOOL || record(declared)) && principal_continuation(s->inference, &s->scope, initializer->a))
        return storage;
    /* Only an annotation on the expression itself is a literal context.
       A later conversion of a previously inferred binding cannot alter it. */
    if (initializer->kind == MATCH || initializer->kind == CONDITIONAL || initializer->kind == COALESCE)
        type_expect_join(solver, src, storage);
    quantity_conversion_effect(solver, src, storage, s->scope.effects);
    if (symbolic_refinement_store(solver, src, storage, s->scope.effects, site)) return storage;
    TypeTermKind kind = type_term(solver, src)->kind;
    TypeTermKind target = type_term(solver, storage)->kind;
    if ((kind == LIST_SHAPE && (type_plain_list(declared) || target == LIST_SHAPE)) ||
        (kind == TABLE_SHAPE && table_type(declared)) || target == FUNCTION_SHAPE || target == POINTER_PATTERN_SHAPE)
        type_require_subtype(solver, src, storage, site);
    else
        type_require_storage(solver, src, storage, site, STORE_INITIALIZE);
    return storage;
}

static bool symbolic_redeclare(void *state, const FlowBinding *storage, Type declared, Token *site) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    TypeTermId expected = symbolic_declared_shape(s, declared, site);
    if (type_term(solver, expected)->kind == FUNCTION_SHAPE) {
        type_require_subtype(solver, storage->type, expected, site);
        type_require_subtype(solver, expected, storage->type, site);
    } else type_require_same(solver, storage->type, expected, site);
    return true;
}

static unsigned symbolic_freeze(void *state, unsigned type, Token *site) {
    SymbolicDriver *s = state;
    return type_freeze_shape(s->inference->solver, type, site);
}

static bool symbolic_test(void *state, unsigned condition, Token *site) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    type_require_subtype(solver, condition, type_atom(solver, BOOL | TAINT, site), site);
    return true;
}

static unsigned symbolic_join(void *state, unsigned left, unsigned right, bool append, Token *site) {
    SymbolicDriver *s = state;
    unsigned join = append ? left : type_join_variable(s->inference->solver, site);
    if (!append) type_require_subtype(s->inference->solver, left, join, site);
    type_require_subtype(s->inference->solver, right, join, site);
    return join;
}

static bool symbolic_step(void *state, Token *site, unsigned depth) {
    (void)state;
    if (depth >= PRINCIPAL_DEPTH) error(site, "principal inference nesting limit reached");
    return true;
}

static unsigned symbolic_atomic_declaration(void *state, const FlowBinding *locals, Node *n, unsigned depth) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    TypeTermId type = type_atom(solver, n->type, n->name);
    if (n->a) {
        unsigned initial = symbolic_expression(s, locals, n->a, depth, false);
        type_require_subtype(solver, initial, type, n->a->token);
    }
    return type;
}

static void symbolic_reject(Token *site, const char *what) {
    unsupported(site, what);
}

static void symbolic_predicate_clause(void *state, const FlowBinding *locals, Node *clause,
                                      Reason reason, unsigned depth) {
    const SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    PrincipalScope scope = s->scope;
    scope.locals = locals;
    scope.contract = reason == P_ASSERT && !clause->mode ? R_OK : reason;
    // Proof and comptime predicates are checked, not executed by the function.
    if (clause->mode) scope.effects = type_effect_row(solver, clause->token);
    unsigned predicate = expression_type(s->inference, &scope, clause->a, depth + 1);
    type_require_subtype(solver, predicate, type_atom(solver, BOOL | TAINT, clause->token), clause->token);
    if (clause->mode) return;
    if (clause->a->kind == LITERAL && is(clause->a->token, "false")) {
        type_reason_add(solver, scope.effects, 1u << reason);
    } else if (clause->a->kind != LITERAL || !is(clause->a->token, "true")) {
        // Range analysis and proof can still discharge a nonconstant runtime clause.
        type_reason_defer(solver, scope.effects, 1u << reason);
    }
}

static uint64_t symbolic_assigned_outputs(void *state) {
    return ((SymbolicDriver *)state)->scope.assigned_outputs;
}

static void symbolic_set_outputs(void *state, uint64_t mask) {
    ((SymbolicDriver *)state)->scope.assigned_outputs = mask;
}

static unsigned symbolic_bare_result(void *state, Token *site) {
    const SymbolicDriver *s = state;
    return principal_bare_result(s->inference, &s->scope, site);
}

static unsigned symbolic_return_result(void *state, const FlowBinding *locals, Node *n, unsigned depth) {
    SymbolicDriver *driver = state;
    PrincipalScope scope = driver->scope;
    scope.locals = locals;
    return principal_return_value(driver->inference, &scope, n, depth + 1);
}

static ResultFlow symbolic_match_statement(void *, const FlowBinding *, Node *, unsigned, unsigned);

static ResultFlow symbolic_precheck(void *, const FlowBinding *, Node *, unsigned, unsigned);

static unsigned symbolic_tail_result(void *state, const FlowBinding *locals, Node *n, unsigned depth) {
    SymbolicDriver *driver = state;
    Function *caller = driver->scope.function;
    Function *callee = plain_call(caller, locals, n->a);
    // A known nominal receiver has a statically selected method just as
    // a plain function name has a statically selected declaration. Infer
    // the full method application below, not a separate result shortcut.
    if (!callee && n->a->kind == METHOD && is(n->a->token, ".") && n->a->a->kind == IDENT) {
        Token *name = n->a->a->token;
        const FlowBinding *local = local_binding(locals, name);
        int parameter = scope_parameter(caller, name);
        Type type = local ? type_single_atom(driver->inference->solver, local->type) :
                            parameter >= 0 ? caller->params[parameter].type : UNKNOWN;
        Record *receiver = record(type);
        if (!receiver && !local && caller->receiver && is(name, "this")) receiver = caller->receiver;
        if (receiver && !receiver->dynamic && !receiver->interface && !receiver->view_of)
            callee = find_method(receiver, n->a->name);
    }
    if (!callee) unsupported(n->token, "this tail target in principal inference");
    for (int j = 0; j < callee->count; ++j)
        if (callee->params[j].atomic) error(n->token, "become cannot forward linear or borrowed arguments");
    if (caller->inlining == INLINE_CALL || callee->inlining == INLINE_CALL)
        error(n->token, "become requires non-inline caller and callee");
    for (Node *clause = caller->contracts; clause; clause = clause->next)
        if (is(clause->token, "ensures"))
            error(n->token, "become is not in tail position before a postcondition");
    return symbolic_expression(state, locals, n->a, depth, false);
}

static ResultFlow symbolic_loop_body(void *, const FlowBinding *, Node *, unsigned, unsigned);
static ResultFlow symbolic_apply_scope(void *, const FlowBinding *, Node *, unsigned, unsigned);
static ResultFlow symbolic_parallel_scope(void *, const FlowBinding *, Node *, unsigned, unsigned);

static const FlowLabelScope *symbolic_label_scope(void *state, const FlowLabelScope *scope) {
    SymbolicDriver *s = state;
    const FlowLabelScope *outer = s->labels;
    s->labels = scope;
    return outer;
}

static bool goto_back_edge(const FlowLabelScope *scope, Node *n) {
    for (Node *name = n->b; name; name = name->next) {
        for (const FlowLabelScope *block = scope; block; block = block->outer) {
            Node *target = block->body;
            while (target && (target->kind != GOTO_LABEL || !is(target->token, name->token->text)))
                target = target->next;
            if (!target) continue;
            if (target->token->start < n->token->start) return true;
            break;
        }
    }
    return false;
}

static bool symbolic_goto(void *state, const FlowBinding *bindings, Node *n, unsigned depth) {
    SymbolicDriver *s = state;
    TypeSolver *solver = s->inference->solver;
    // Named result definite assignment must eventually join across incoming
    // goto edges, not inherit the previous lexical block's assigned bits.
    if (s->scope.all_outputs)
        unsupported(n->token, "goto with named result assignment in principal inference");
    if (n->kind == GOTO_LABEL) return true;
    if (n->a) {
        unsigned labels = 0;
        for (Node *name = n->b; name; name = name->next) ++labels;
        unsigned selector = symbolic_expression(state, bindings, n->a, depth, false);
        if (selector == flow_unknown) return false;
        type_goto_selector(solver, selector, labels, s->scope.effects, s->scope.function->module, n->a->token);
    }
    // Only back edges inside metered contexts charge work. Let concrete
    // control-flow checking discharge the potential budget error.
    if (goto_back_edge(s->labels, n))
        type_reason_defer(solver, s->scope.effects, 1u << E_BUDGET);
    return true;
}

/* A work allowance is a lexical linear capability, not a first-class
 * numeric value. Only its credit expression participates in the ordinary
 * algebraic subtype/storage constraints. */
static void symbolic_fuel_credit(SymbolicDriver *driver, const FlowBinding *bindings,
                                 Node *fuel, unsigned depth) {
    PrincipalScope scope = driver->scope;
    scope.locals = bindings;
    TypeSolver *solver = driver->inference->solver;
    TypeTermId units = expression_type(driver->inference, &scope, fuel->b->a, depth + 1);
    TypeTermId credit = type_atom(solver, I64, fuel->token);
    type_require_subtype(solver, units, credit, fuel->token);
    type_require_storage(solver, units, credit, fuel->token, STORE_CONVERTIBLE);
}

static bool symbolic_fuel_binding(void *state, const FlowBinding *bindings, Node *n,
                                  unsigned depth, FlowBinding *entry) {
    SymbolicDriver *driver = state;
    Function *function = driver->scope.function;
    Token *name = n->a->token;
    if (n->a->kind != IDENT || is(name, "_") || n->type || n->mode == 2 ||
        local_binding(bindings, name) || scope_parameter(function, name) >= 0)
        error(name, "fuel needs a new immutable binding");
    if (!n->mode && function->explicit_locals)
        error(name, "implicit declaration of '%s', use let", name->text);
    Node *fuel = work_allowance_input(n->b);
    if (fuel->kind == IDENT) error(fuel->token, "cannot copy a work allowance");
    symbolic_fuel_credit(driver, bindings, fuel, depth);
    *entry = (FlowBinding){.name = name, .type = type_atom(driver->inference->solver, VOID, name),
                           .previous = bindings, .fuel = true};
    return true;
}

static bool symbolic_excluded_condition(void *state, const FlowBinding *bindings, Node *n) {
    SymbolicDriver *driver = state;
    Program *p = driver->inference->program;
    // With no contextual/simulation scheduler the builtin is exactly
    // false. Keep both branches when the simulation context is open.
    return !p->contexts && !p->trials && builtin_named(driver->scope.function, bindings, n, "chaos");
}

static void principal_bound(Inference *s, TypeTermId value, const TypeRule *rule, Token *site, unsigned depth);

/* The literal creates a list of borrowed receiver packets, not an
 * invariant mutable list of the original classes. Validate each
 * nominal source and its exact interface contract independently;
 * the ordinary borrow checker still owns all source lifetimes. */
static unsigned symbolic_view_initializer(void *state, const FlowBinding *locals, Node *n, unsigned depth) {
    SymbolicDriver *driver = state;
    Inference *s = driver->inference;
    PrincipalScope scope = driver->scope;
    scope.locals = locals;
    Type view_type = element(n->type);
    Record *view = record(view_type), *base = view->view_of;
    if (n->mode == 2 || n->mode == 3) error(n->a->token,"a dynamic view is a read-only borrow");
    for (Node *item = n->b->a; item; item = item->next) {
        if (item->kind != IDENT && item->kind != INDEX)
            error(item->token,"a stored dynamic view needs a named receiver");
        TypeTermId source = expression_type(s,&scope,item,depth+1);
        TypeTermId target = type_atom(s->solver,view_type,item->token);
        if (base->interface) {
            type_require_storage(s->solver,source,target,item->token,STORE_INTERFACE_BORROW);
            Type actual = type_single_atom(s->solver,source);
            Record *record_type = record(actual);
            if (!record_type || !record_type->view_of)
                principal_bound(s,source,base->interface,item->token,depth+1);
        } else type_require_storage(s->solver,source,target,item->token,STORE_DYNAMIC_BORROW);
    }
    if (n->b->a) {
        type_effect_add(s->solver,scope.effects,1u<<EFFECT_ALLOC,false);
        type_reason_add(s->solver,scope.effects,1u<<E_MEMORY);
    }
    return type_atom(s->solver,n->type,n->a->token);
}

static ResultFlow symbolic_cpu_scope(void *state, const FlowBinding *bindings, Node *n,unsigned depth,unsigned loops);
static ResultFlow symbolic_comptime_branch(void *state,const FlowBinding *bindings,Node *n,unsigned depth,unsigned loops);

static const FlowDriver symbolic_driver = {
    symbolic_expression, symbolic_evaluate, symbolic_tuple_binding, symbolic_iterate, symbolic_loop_bound, symbolic_test, symbolic_store, symbolic_update, symbolic_write_place, symbolic_annotation, symbolic_freeze,
    symbolic_join, symbolic_step, symbolic_reject, symbolic_match_statement, symbolic_predicate_clause, symbolic_bare_result, symbolic_bind_iteration, symbolic_atomic_declaration,
    symbolic_tail_result, symbolic_precheck, symbolic_loop_body, symbolic_fixed_binding,
    symbolic_assigned_outputs, symbolic_set_outputs, symbolic_return_result, symbolic_redeclare,
    symbolic_apply_scope, symbolic_parallel_scope, symbolic_parameter_storage, symbolic_goto, symbolic_label_scope,
    symbolic_fuel_binding, symbolic_discard, symbolic_row_layout, symbolic_observation, symbolic_excluded_condition,
    symbolic_view_initializer, symbolic_cpu_scope, symbolic_comptime_branch
};

/* Reuse concrete profile selection. The selected branch has no runtime
 * condition and only its reachable body contributes type/effect bounds.
 * A contextual CPU ceiling or outer specialized target is deliberately
 * left to the existing concrete checker until its context is modelled. */
static ResultFlow symbolic_cpu_scope(void *state,const FlowBinding *bindings,Node *n,unsigned depth,unsigned loops) {
    SymbolicDriver *source = state;
    PrincipalScope *scope = &source->scope;
    Program *program = source->inference->program;
    if (scope->contextual || scope->function->targets) {
        SymbolicDriver nested = *source;
        nested.scope.profile = 0;
        return collect_flow(&symbolic_driver,&nested,scope->function,bindings,n->b->a,depth+1,loops);
    }
    Check selection = {.program=program,.profile=(uint8_t)scope->profile};
    CpuChoices cases = cpu_choices(&selection,n->a);
    ResultFlow combined = {.valid=true,.complete=true};
    for (unsigned j=0;j<cases.count;++j) {
        SymbolicDriver nested = *source;
        nested.scope.profile = cases.modes[j];
        ResultFlow branch = collect_flow(&symbolic_driver,&nested,scope->function,bindings,n->b->a,depth+1,loops);
        if (!branch.valid) return (ResultFlow){0};
        if (branch.returned) merge_result(&symbolic_driver,source,&combined,branch.result,n->token);
        combined.assigned = j ? named_output_join(combined.assigned,branch.assigned,combined.complete,branch.complete) : branch.assigned;
        combined.complete &= branch.complete;
    }
    return combined;
}

static bool symbolic_target_field(SymbolicDriver *driver,const FlowBinding *bindings,Node *n,uint64_t *value) {
    Node *root=n;
    while (root->kind == FIELD) root=root->a;
    if (root->kind != IDENT || !is(root->token,"target") || local_binding(bindings,root->token) ||
        scope_parameter(driver->scope.function,root->token) >= 0 || ordinary_receiver_field(driver->scope.function,root->token)) return false;
    return target_numeric_field(driver->inference->program,driver->scope.profile,n,value);
}

static bool symbolic_target_relation(SymbolicDriver *driver,const FlowBinding *bindings,Node *left_node,Node *right_node,
                                     Operator op,Token *site) {
    if (op < EQ || op > GE) unsupported(site,"this compile-time profile comparison in principal inference");
    uint64_t left,right;
    bool a=symbolic_target_field(driver,bindings,left_node,&left);
    bool b=symbolic_target_field(driver,bindings,right_node,&right);
    if (!a && b && literal(left_node)) {
        Literal number=parse_literal(left_node,U64,UNKNOWN);
        if (number.type == U64) { left=number.bits; a=true; }
    }
    if (!b && a && literal(right_node)) {
        Literal number=parse_literal(right_node,U64,UNKNOWN);
        if (number.type == U64) { right=number.bits; b=true; }
    }
    if (!a || !b) unsupported(site,"this compile-time profile condition in principal inference");
    return relation(op,compare_numbers(U64,left,right));
}

static ResultFlow symbolic_comptime_branch(void *state,const FlowBinding *bindings,Node *n,unsigned depth,unsigned loops) {
    SymbolicDriver *driver=state;
    Node *condition=n->a;
    bool choice;
    if (condition->kind == LITERAL && (is(condition->token,"true") || is(condition->token,"false")))
        choice=is(condition->token,"true");
    else if (driver->scope.profile && condition->kind == CHAIN) {
        choice=true;
        Node *left=condition->a;
        for (Node *part=condition->b;part && choice;part=part->next) {
            choice=symbolic_target_relation(driver,bindings,left,part->a,part->mode,part->token);
            left=part->a;
        }
    } else unsupported(condition->token,"this compile-time condition in principal inference");
    Node *selected=choice ? n->b : n->c;
    if (!selected) return (ResultFlow){.valid=true,.assigned=driver->scope.assigned_outputs};
    return collect_flow(&symbolic_driver,driver,driver->scope.function,bindings,
                         selected->kind == BLOCK ? selected->a : selected,depth+1,loops);
}

static ResultFlow symbolic_loop_body(void *state, const FlowBinding *bindings, Node *body,
                                      unsigned depth, unsigned loops) {
    SymbolicDriver driver = *(SymbolicDriver *)state;
    driver.scope.in_loop = true;
    return collect_flow(&symbolic_driver, &driver, driver.scope.function, bindings, body, depth, loops);
}

/* Workers left to a scope report when it ends, but only at an end without a
 * failure of its own. */
static PrincipalRoute scope_end(ResultFlow flow) {
    return flow.returned || !flow.complete ? ROUTE_REPORT : ROUTE_MAY_REPORT;
}

static ResultFlow symbolic_thread_scope(SymbolicDriver *driver, const FlowBinding *bindings, Node *n,
                                        unsigned depth, unsigned loops) {
    TypeSolver *solver = driver->inference->solver;
    PrincipalScope outer = driver->scope;
    driver->scope.threads = type_effect_row(solver, n->token);
    driver->scope.in_threads = true;
    ResultFlow flow = collect_flow(&symbolic_driver, driver, outer.function, bindings, n->a->a, depth + 1, loops);
    type_route_reasons(solver, driver->scope.threads, outer.effects, 0, scope_end(flow), n->token);
    type_effect_open(solver, outer.effects, 0);
    driver->scope.threads = outer.threads;
    driver->scope.in_threads = outer.in_threads;
    return flow;
}

static void symbolic_count(SymbolicDriver *driver, const FlowBinding *bindings, Node *count, unsigned depth) {
    if (count->kind == LITERAL) return;
    PrincipalScope scope = driver->scope;
    scope.locals = bindings;
    TypeSolver *solver = driver->inference->solver;
    TypeTermId value = expression_type(driver->inference, &scope, count, depth + 1);
    type_require_storage(solver, value, type_atom(solver, I32, count->token), count->token, STORE_CONVERTIBLE);
}

static void symbolic_setting(SymbolicDriver *driver, const FlowBinding *bindings, const Binding *b, unsigned depth) {
    const Node *count = b->expression ? b->expression->b : NULL;
    if (b->kind == HANDLER_SLOT || (b->kind == AUTHORITY_SLOT && b->expression->kind != IDENT))
        type_effect_open(driver->inference->solver, driver->scope.effects, ~0u);
    if ((b->kind == SCHED_SLOT && !b->simulated_threads && count) || (b->kind == ALLOC_SLOT && b->region == SCOPE_NODE))
        symbolic_count(driver, bindings, count->a, depth);
    if (b->kind != BUDGET_SLOT) return;
    // The work allowance's credit and lexical linear capability are
    // constrained here, before the concrete checker accounts for consumption.
    Node *fuel = work_allowance_input(b->expression);
    if (fuel->kind != IDENT) {
        symbolic_fuel_credit(driver, bindings, fuel, depth);
        return;
    }
    const FlowBinding *binding = local_binding(bindings, fuel->token);
    if (!binding || !binding->fuel) error(fuel->token, "budget needs a Fuel or Budget binding");
    for (const PrincipalFuelUse *use = driver->fuel_uses; use; use = use->outer)
        if (use->binding == binding) error(fuel->token, "work allowance '%s' is already active", fuel->token->text);
    PrincipalFuelUse *use = allocate(sizeof(*use));
    *use = (PrincipalFuelUse){.binding = binding, .outer = driver->fuel_uses};
    driver->fuel_uses = use;
}

static ResultFlow symbolic_apply_scope(void *state, const FlowBinding *bindings, Node *n,
                                       unsigned depth, unsigned loops) {
    SymbolicDriver *driver = state;
    Inference *s = driver->inference;
    if (!principal_block(n->a))
        unsupported(n->token, "this apply body in principal inference");
    if (n->kind == THREAD_SCOPE) return symbolic_thread_scope(driver, bindings, n, depth, loops);
    const PrincipalFuelUse *fuel = driver->fuel_uses;
    PrincipalScope outer = driver->scope;
    Scope *settings = context_scope(s->program, n);
    for (const Binding *b = settings->bindings; b; b = b->next) symbolic_setting(driver, bindings, b, depth);
    driver->scope.context = bind_scope(s->program, outer.context, settings);
    driver->scope.contextual = true;
    type_reason_defer(s->solver, outer.effects, scope_reasons(driver->scope.context, settings));
    type_effect_open(s->solver, outer.effects, 0);
    bool scheduler = scope_scheduler(driver->scope.context, settings) != NULL;
    // A simulated test keeps its own scheduler in place of any other.
    bool installed = outer.in_context || !simulated_program(s->program);
    if (scheduler) {
        driver->scope.effects = type_effect_row(s->solver, n->token);
        driver->scope.in_scheduler = installed;
    }
    ResultFlow flow = collect_flow(&symbolic_driver, driver, outer.function, bindings, n->a->a, depth + 1, loops);
    if (scheduler) type_route_reasons(s->solver, driver->scope.effects, outer.effects, 0,
                                      installed ? scope_end(flow) : ROUTE_MAY_REPORT, n->token);
    driver->scope.effects = outer.effects;
    driver->scope.context = outer.context;
    driver->scope.contextual = outer.contextual;
    driver->scope.in_scheduler = outer.in_scheduler;
    driver->fuel_uses = fuel;
    return flow;
}

static ResultFlow symbolic_parallel_scope(void *state, const FlowBinding *bindings, Node *n,
                                          unsigned depth, unsigned loops) {
    SymbolicDriver *driver = state;
    TypeSolver *solver = driver->inference->solver;
    if (!n->a || (n->a->kind != EACH && n->a->kind != FOR))
        unsupported(n->token, "this parallel iteration in principal inference");
    // The iteration and reduction share the lexical storage constraints.
    // Chunk scheduling, disjointness and overflow are checked concretely;
    // no workers are started when the interval is proved empty. Its
    // workers cannot fail with records.
    type_effect_open(solver, driver->scope.effects, ~TYPED_FAILURES);
    type_reason_defer(solver, driver->scope.effects, (1u << E_MEMORY) | (1u << E_DENIED) | (1u << P_OVERFLOW));
    Node iteration = *n->a, initializer;
    if (iteration.kind == FOR && iteration.a && iteration.a->kind == ASSIGN && !iteration.a->mode) {
        // Counted parallel syntax introduces its own index regardless of
        // the surrounding function's explicit-local declaration policy.
        initializer = *iteration.a;
        initializer.mode = 2;
        iteration.a = &initializer;
    }
    return collect_flow(&symbolic_driver, driver, driver->scope.function, bindings, &iteration, depth + 1, loops);
}

static ResultFlow symbolic_precheck(void *state, const FlowBinding *bindings, Node *n,
                                     unsigned depth, unsigned loops) {
    SymbolicDriver *driver = state;
    Inference *s = driver->inference;
    PrincipalScope scope = driver->scope;
    scope.locals = bindings;
    if (n->b->mode) unsupported(n->token, "this precheck body in principal inference");
    for (Node *part = n->a; part; part = part->next) {
        if (part->name) {
            if (local_binding(scope.locals, part->name) || scope_parameter(scope.function, part->name) >= 0)
                error(part->name, "precheck binding cannot shadow a local or parameter");
            PrincipalScope source = scope;
            source.effects = type_effect_row(s->solver, part->token);
            source.early_return = NULL;
            TypeTermId value = expression_type(s, &source, part->a, depth + 1);
            type_replace_reasons(s->solver, source.effects, scope.effects, ABSENT_MASK, 1u << P_PRECHECK, part->token);
            FlowBinding *binding = allocate(sizeof(*binding));
            *binding = (FlowBinding){.name = part->name, .type = value, .previous = scope.locals};
            scope.locals = binding;
        } else {
            TypeTermId predicate = expression_type(s, &scope, part->a, depth + 1);
            type_require_subtype(s->solver, predicate, type_atom(s->solver, BOOL | TAINT, part->token), part->token);
            if (part->a->kind == LITERAL && is(part->a->token, "false"))
                type_reason_add(s->solver, scope.effects, 1u << P_PRECHECK);
            else if (part->a->kind != LITERAL || !is(part->a->token, "true"))
                type_reason_defer(s->solver, scope.effects, 1u << P_PRECHECK);
        }
    }
    return collect_flow(&symbolic_driver, driver, scope.function, scope.locals, n->b->a, depth + 1, loops);
}

static ResultFlow symbolic_match_statement(void *state, const FlowBinding *bindings, Node *n,
                                          unsigned depth, unsigned loops) {
    SymbolicDriver *driver = state;
    Inference *s = driver->inference;
    PrincipalScope scope = driver->scope;
    scope.locals = bindings;
    bool pattern_match = n->type != 0;
    if (pattern_match && n->name) unsupported(n->name, "this pattern assignment in principal inference");
    OutcomeSubject subject = {0};
    if (pattern_match) subject.success = expression_type(s, &scope, n->a, depth + 1);
    else subject = outcome_subject(s, &scope, n, depth);
    TypeTermId success = subject.success;
    uint64_t target_bit = 0;
    if (n->name) {
        const FlowBinding *target = local_binding(bindings, n->name);
        if (!target || !target->writable)
            unsupported(n->name, "this outcome assignment target in principal inference");
        type_require_store(s->solver, success, target->type, n->name);
        target_bit = output_bit(target);
    }
    bool has_success = false, arms_exit = true;
    const TypeTerm *shape = type_term(s->solver, success);
    bool never_returns = shape->kind == ATOM_SHAPE && shape->atom == NEVER;
    uint64_t incoming = scope.assigned_outputs;
    ResultFlow result = {.valid = true, .assigned = incoming};
    bool continuing = false;
    for (Node *arm = n->b; arm; arm = arm->next) {
        driver->scope.assigned_outputs = named_output_outcome(incoming, target_bit,
                                    !pattern_match && arm->mode == OK, !pattern_match && arm->mode == PANIC);
        PatternScope pattern = {0};
        const FlowBinding *locals;
        if (pattern_match) {
            principal_pattern_arm(s, &scope, &pattern, arm, success, depth);
            locals = pattern.scope;
        } else {
            has_success |= arm->mode == OK || arm->mode == OTHERWISE;
            locals = outcome_bindings(s, &scope, arm, &subject);
        }
        ResultFlow arm_flow = collect_flow(&symbolic_driver, driver, scope.function, locals, arm->a, depth + 1, loops);
        if (!arm_flow.valid) return (ResultFlow){0};
        arms_exit &= arm_flow.complete;
        if (!arm_flow.complete) {
            result.assigned = continuing ? result.assigned & arm_flow.assigned : arm_flow.assigned;
            continuing = true;
        }
        if (arm_flow.returned)
            merge_result(&symbolic_driver, driver, &result, arm_flow.result, arm->token);
    }
    if (!pattern_match && !has_success && !never_returns) {
        uint64_t accepted = named_output_outcome(incoming, target_bit, true, false);
        result.assigned = continuing ? result.assigned & accepted : accepted;
    }
    result.complete = (pattern_match || has_success || never_returns) && arms_exit;
    driver->scope.assigned_outputs = result.assigned;
    return result;
}

static bool supported_principal_rule(const TypeRule *rule) {
    if (!rule) return true;
    if (rule->open) return false;
    if (rule->kind == CALLABLE || rule->kind == TYPE_LIST) return true;
    if (rule->kind != STRUCTURAL && rule->kind != EXPLICIT_INTERFACE && rule->kind != SEALED_INTERFACE) return false;
    for (const TypeMember *member = rule->members; member; member = member->next) {
        const Function *f = member->signature;
        if (f->result_access || (member->method && f->member)) return false;
        if (!member->method) continue;
        if (!f->result || (f->result != VOID && !principal_atom(f->result)) || f->count > MAX_ARGS) return false;
        for (int j = 0; j < f->count; ++j) {
            const Param *a = &f->params[j];
            if (!principal_atom(a->type) || a->value || a->reference || a->rest || a->atomic ||
                a->copy || a->shape) return false;
        }
    }
    return true;
}

/* A declared signature bounds what its implementations fail with, but not
 * what they leave to their caller's scheduler. */
static void contract_reasons(Inference *s, EffectRowId effects, const Function *f, Token *site) {
    unsigned reasons = declared_reasons(f);
    bool records = f->outcome_row.count > (size_t)__builtin_popcount(f->reason_mask) ||
                   !(~reasons & ERROR_MASK) || !(~reasons & PANIC_MASK);
    type_effect_open(s->solver, effects, reasons | (records ? TYPED_FAILURES : 0));
    if (s->program->contexts) type_tasks_open(s->solver, effects);
    type_signature_outcomes(s->solver, effects, reasons, f->outcome_row, site);
}

static void principal_method_bound(Inference *s, unsigned receiver, const TypeRule *rule,
                                   const Function *f, Token *site, unsigned depth) {
    TypeTermId params[MAX_ARGS];
    for (int j = 0; j < f->count; ++j)
        params[j] = concrete_shape(s, f->params[j].type, rule->module, site, depth + 1);
    TypeTermId result = concrete_shape(s, f->result, rule->module, site, depth + 1);
    EffectRowId effects = type_effect_row(s->solver, site);
    contract_reasons(s, effects, f, site);
    if (f->constraint && f->constraint->effects)
        type_effect_limit(s->solver, effects, f->constraint->allowed, site);
    unsigned arrow = type_function(s->solver, params, (unsigned)f->count, result, effects, site);
    PrincipalMethod *entry = allocate(sizeof(*entry));
    *entry = (PrincipalMethod){.receiver = receiver, .arrow = arrow, .signature = f, .next = s->methods};
    s->methods = entry;
    // A contract is not an invocation. Resolve it against the eventual layout but
    // do not add effects merely because the function accepts such a receiver.
    unsigned implementation = type_method_requirement(s->solver, receiver, params, (unsigned)f->count,
                                                      rule->module, f, site);
    type_operator_effect_row(s->solver, effects);
    type_require_subtype(s->solver, implementation, result, site);
    type_require_subtype(s->solver, result, implementation, site);
}

static void principal_bound(Inference *s, TypeTermId value, const TypeRule *rule, Token *site, unsigned depth) {
    if (!rule) return;
    if (rule->kind == TYPE_LIST) {
        type_require_type_list(s->solver, value, rule, site);
    } else if (rule->kind == CALLABLE) {
        TypeTermId arrow = callable_shape(s, rule, rule->module, site, depth + 1);
        type_require_subtype(s->solver, value, arrow, site);
    } else {
        if (rule->kind == EXPLICIT_INTERFACE || rule->kind == SEALED_INTERFACE)
            type_require_nominal_interface(s->solver, value, rule, site);
        for (const TypeMember *member = rule->members; member; member = member->next) {
            const Function *f = member->signature;
            if (member->method) {
                principal_method_bound(s, value, rule, f, site, depth);
                continue;
            }
            TypeTermId field_type = type_variable(s->solver, f->name);
            TypeTermId field = type_field(s->solver, f->name, rule->module, field_type, false);
            TypeTermId exact = concrete_shape(s, f->result, rule->module, site, depth + 1);
            type_require_subtype(s->solver, value, field, site);
            type_require_subtype(s->solver, field_type, exact, site);
            type_require_subtype(s->solver, exact, field_type, site);
        }
    }
}

static bool generic_variable(Type type, unsigned count) {
    return (!pointer_type(type) && (type & TYPE_VARIABLE) &&
            list_leaf(type) == variable_type(variable_index(type)) && variable_index(type) < count);
}

static bool generic_pointer_variable(Type type, unsigned count) {
    return pointer_type(type) && !(type & OPTIONAL_POINTER) && generic_variable(pointee(type), count);
}

static bool principal_open_type(Type type, unsigned count, bool *typed, bool *sized, unsigned *budget) {
    if (generic_variable(type, count)) { typed[variable_index(type)] = true; return true; }
    if (open_type(type)) return principal_application(type, count, typed, sized, budget);
    return type == VOID || principal_atom(type) || callable_view_rule(list_leaf(type));
}

static bool principal_callable_pattern(const TypeRule *rule, unsigned count, bool *typed, bool *sized, unsigned *budget) {
    if (!rule || rule->kind != CALLABLE || !rule->members || !*budget) return false;
    --*budget;
    const Function *signature = rule->members->signature;
    if (!signature->result || signature->count > MAX_ARGS) return false;
    for (int j = 0; j < signature->count; ++j) {
        const Param *param = &signature->params[j];
        if (!param->type || param->value || param->reference || param->rest || param->atomic ||
            !principal_open_type(param->type, count, typed, sized, budget)) return false;
    }
    return principal_open_type(signature->result, count, typed, sized, budget);
}

static bool principal_application(Type type, unsigned count, bool *typed, bool *sized, unsigned *budget) {
    if (generic_pointer_variable(type, count)) {
        typed[variable_index(pointee(type))] = true;
        return true;
    }
    if (pointer_type(type)) {
        // The pointee's generic record arguments are invariant, just like a
        // direct T pointer. Optional and linked-pool patterns stay separate.
        if ((type & OPTIONAL_POINTER) || !*budget || !open_type(pointee(type))) return false;
        --*budget;
        return principal_application(pointee(type), count, typed, sized, budget);
    }
    if (open_table(type)) {
        if (!*budget) return false;
        --*budget;
        Type item = item_pattern(type);
        return principal_open_type(key_pattern(type), count, typed, sized, budget) &&
               (!item || principal_open_type(item, count, typed, sized, budget));
    }
    TypeRule *callable = callable_view_rule(list_leaf(type));
    if (callable) return principal_callable_pattern(callable, count, typed, sized, budget);
    unsigned levels = list_depth(type);
    if (levels) {
        if (levels > *budget) return false;
        *budget -= levels;
        return principal_application(list_leaf(type), count, typed, sized, budget);
    }
    if (!*budget) return false;
    --*budget;
    Record *r = record(type);
    if (!r || r->type != type || !r->application || !r->application->open) return false;
    const RecordApplication *app = r->application;
    Record *model = app->model;
    // A constructor governs creation, not the nominal field shape of a
    // value that already exists. Project applied arguments independently;
    // constructor calls themselves still require their own constraints.
    if (model == r || model->count > MAX_ARGS || !model->module ||
        model->base || model->destroyers || model->pool ||
        model->links || model->view_of || model->capability || model->dynamic)
        return false;
    const Scheme *scheme = model_scheme(model);
    if (!scheme || scheme->count != app->count || app->count > MAX_ARGS) return false;
    bool type_field_use[MAX_ARGS] = {0}, size_field_use[MAX_ARGS] = {0};
    // A union's applications bind the same type/size arguments in every
    // variant payload; the discriminant itself is not a type argument.
    int payloads = model->tag_type ? model->count : 1;
    for (int k = 0; k < payloads; ++k) {
        Record *payload = model->tag_type ? record(model->fields[k].type) : model;
        if (!payload || payload->count > MAX_ARGS) return false;
        for (int j = 0; j < payload->count; ++j) {
            const Field *field = &payload->fields[j];
            if (!field->name || field->merged) return false;
            if (field->shape) {
                if (!list_depth(field->type) && !string(field->type)) return false;
                if (field->shape & SHAPE_VARIABLE) {
                    unsigned index = field->shape & ~SHAPE_VARIABLE;
                    if (index >= app->count) return false;
                    size_field_use[index] = true;
                }
            }
            if (generic_variable(field->type, app->count)) type_field_use[variable_index(field->type)] = true;
            else if (open_type(field->type)) {
                if (!principal_application(field->type, app->count, type_field_use, size_field_use, budget)) return false;
            } else if (!principal_atom(field->type)) return false;
        }
    }
    for (unsigned j = 0; j < app->count; ++j) {
        Type arg = app->arguments[j];
        const Formal *formal = &scheme->formals[j];
        bool size = formal->dimension || size_field_use[j];
        if (size) {
            if (formal->by_type || formal->bound || formal->callable || type_field_use[j]) return false;
            if (arg & SIZE_ARGUMENT) {
                if (arg == SIZE_ARGUMENT) return false;
            } else if (generic_variable(arg, count) && !list_depth(arg)) sized[variable_index(arg)] = true;
            else return false;
        } else {
            if ((!formal->by_type && !type_field_use[j]) || formal->callable || formal->bound ||
                (arg & SIZE_ARGUMENT)) return false;
            if (generic_variable(arg, count)) typed[variable_index(arg)] = true;
            else if (open_type(arg)) {
                if (!principal_application(arg, count, typed, sized, budget)) return false;
            } else if (!principal_atom(arg)) return false;
        }
    }
    return true;
}

static bool supported_principal_scheme(const Function *f, uint64_t *dimensions) {
    const Scheme *scheme = f->scheme;
    *dimensions = 0;
    if (!scheme) return true;
    if (scheme->count > MAX_ARGS) return false;
    bool typed[MAX_ARGS] = {0}, sized[MAX_ARGS] = {0}, application = false;
    unsigned budget = PRINCIPAL_DEPTH * 2;
    for (int j = 0; j < f->count; ++j) {
        const Param *parameter = &f->params[j];
        if (parameter->shape) {
            const TypePattern *pattern = &scheme->parameters[j];
            Type layout = pattern->variable ? pattern->variable :
                          pattern->application ? pattern->application : parameter->type;
            if (!list_depth(layout) && !string(layout)) return false;
            if (parameter->shape & SHAPE_VARIABLE) {
                unsigned index = parameter->shape & ~SHAPE_VARIABLE;
                if (index >= scheme->count) return false;
                sized[index] = true;
            }
        }
        const TypePattern *pattern = &scheme->parameters[j];
        if (pattern->rule && pattern->rule->open) {
            if (!principal_callable_pattern(pattern->rule, scheme->count, typed, sized, &budget)) return false;
            application = true;
        }
        Type app = pattern->application;
        if (!app) continue;
        if (!principal_application(app, scheme->count, typed, sized, &budget)) return false;
        application = true;
    }
    bool constructor = f->member && f->member->code == CONSTRUCTOR && generic_record(f->receiver);
    if (constructor) {
        if (!principal_application(receiver_pattern(f->receiver), scheme->count, typed, sized, &budget))
            return false;
        application = true;
    }
    if (scheme->dependent && !application) return false;
    if (scheme->result && !generic_variable(scheme->result, scheme->count) &&
        !principal_application(scheme->result, scheme->count, typed, sized, &budget)) return false;
    for (unsigned j = 0; j < scheme->count; ++j) {
        const Formal *formal = &scheme->formals[j];
        if (sized[j]) {
            if (typed[j] || formal->by_type || formal->bound || formal->callable || (!constructor && formal->anchor < 0)) return false;
            *dimensions |= UINT64_C(1) << j;
        } else if ((!formal->by_type && !typed[j]) || !supported_principal_rule(formal->bound) ||
                   formal->dimension || (!constructor && formal->anchor < 0 && !formal->callable)) return false;
    }
    for (int j = 0; j < f->count; ++j) {
        const TypePattern *p = &scheme->parameters[j];
        if (!(p->rule && p->rule->open && p->rule->kind == CALLABLE) && !supported_principal_rule(p->rule)) return false;
        if (p->variable && (!generic_variable(p->variable, scheme->count) ||
                            sized[variable_index(p->variable)])) return false;
    }
    if (scheme->result & TYPE_VARIABLE && sized[variable_index(scheme->result)]) return false;
    return true;
}

static TypeTermId generic_layout(TypeSolver *s, Type pattern, const TypeTermId *formals, Token *site) {
    if (pointer_type(pattern)) {
        if (!generic_pointer_variable(pattern, MAX_ARGS))
            unsupported(site, "this generic pointer layout in principal inference");
        return type_pointer_pattern(s, pattern, formals[variable_index(pointee(pattern))], site);
    }
    TypeTermId type = formals[variable_index(pattern)];
    for (unsigned depth = list_depth(pattern); depth; --depth)
        type = type_freeze_shape(s, type_list_shape(s, type, site), site);
    return type;
}

static TypeTermId generic_projection(Inference *s, Record *model, const TypeTermId *args,
                                      Module *module, Token *site, unsigned depth,
                                      Type nominal, bool writable) {
    if (depth >= PRINCIPAL_DEPTH || model->count > MAX_ARGS)
        unsupported(site, "this generic record projection in principal inference");
    TypeTermId fields[MAX_ARGS];
    if (model->tag_type) {
        // The projection is a tuple of payload shapes, not record fields
        // of the sum itself. Only a variant pattern may expose a payload.
        for (int j = 0; j < model->count; ++j) {
            Record *payload = record(model->fields[j].type);
            if (!payload) fatal("missing generic union payload");
            fields[j] = generic_projection(s, payload, args, payload->module, site, depth + 1, UNKNOWN, false);
        }
        return type_tuple_shape(s->solver, fields, (unsigned)model->count, site);
    }
    unsigned count = 0;
    for (int j = 0; j < model->count; ++j) {
        const Field *field = &model->fields[j];
        if (private_name(field->name) && field->scope != module) continue;
        if (field->merged || (field->shape && !list_depth(field->type) && !string(field->type)))
            unsupported(site, "this fixed generic record field in principal inference");
        TypeTermId value;
        if (field->type & TYPE_VARIABLE) value = generic_layout(s->solver, field->type, args, site);
        else if (open_type(field->type))
            value = generic_application(s, field->type, args, module, site, depth + 1);
        else value = concrete_shape(s, field->type, module, site, depth + 1);
        if (field->shape) {
            TypeTermId dimension = field->shape & SHAPE_VARIABLE ? args[field->shape & ~SHAPE_VARIABLE] :
                type_size(s->solver, field->shape, site);
            value = string(field->type) ? type_fixed_text(s->solver, field->type, dimension, site) :
                type_fixed_record_list(s->solver, value, dimension, site);
        }
        fields[count++] = type_field(s->solver, field->name, field->scope, value, writable && !constant_name(field->name));
    }
    return type_record(s->solver, fields, count, nominal, site);
}

static TypeTermId generic_application_rights(Inference *s, Type pattern, const TypeTermId *formals,
                                             Module *module, Token *site, unsigned depth, bool writable) {
    if (depth >= PRINCIPAL_DEPTH) error(site, "principal inference type nesting limit reached");
    if (generic_pointer_variable(pattern, MAX_ARGS))
        return generic_layout(s->solver, pattern, formals, site);
    if (pointer_type(pattern)) {
        if ((pattern & OPTIONAL_POINTER) || !open_type(pointee(pattern)))
            unsupported(site, "this generic pointer application in principal inference");
        TypeTermId item = generic_application_rights(s, pointee(pattern), formals, module, site, depth + 1,
                                                      !(pattern & CONST_POINTER));
        return type_pointer_pattern(s->solver, pattern, item, site);
    }
    if (open_table(pattern)) {
        Type item = item_pattern(pattern);
        TypeTermId key = generic_component(s, key_pattern(pattern), module, site, depth + 1, formals);
        TypeTermId value = item ? generic_component(s, item, module, site, depth + 1, formals) : 0;
        return type_freeze_shape(s->solver, type_table_shape(s->solver, key, value, item != UNKNOWN,
                                                            (pattern & FLAT_TABLE) != 0, site), site);
    }
    TypeRule *view = callable_view_rule(list_leaf(pattern));
    if (view) {
        TypeTermId value = callable_shape_formals(s, view, module, site, depth + 1, formals);
        for (unsigned levels = list_depth(pattern); levels; --levels)
            value = type_freeze_shape(s->solver, type_list_shape(s->solver, value, site), site);
        return value;
    }
    unsigned levels = list_depth(pattern);
    if (levels) {
        TypeTermId value = generic_application_rights(s, list_leaf(pattern), formals, module, site, depth + 1, writable);
        for (unsigned j = 0; j < levels; ++j)
            value = type_freeze_shape(s->solver, type_list_shape(s->solver, value, site), site);
        return value;
    }
    const RecordApplication *app = record(pattern)->application;
    TypeTermId args[MAX_ARGS];
    Record *model = app->model;
    for (unsigned j = 0; j < app->count; ++j) {
        Type arg = app->arguments[j];
        if (arg & SIZE_ARGUMENT) args[j] = type_size(s->solver, arg & ~SIZE_ARGUMENT, site);
        else if (arg & TYPE_VARIABLE) args[j] = generic_layout(s->solver, arg, formals, site);
        else if (open_type(arg)) args[j] = generic_application(s, arg, formals, module, site, depth + 1);
        else args[j] = concrete_shape(s, arg, module, site, depth + 1);
    }
    TypeTermId projection = generic_projection(s, model, args, module, site, depth, UNKNOWN, writable);
    return type_application(s->solver, model->type, args, app->count, projection, site);
}

static TypeTermId generic_application(Inference *s, Type pattern, const TypeTermId *formals,
                                      Module *module, Token *site, unsigned depth) {
    return generic_application_rights(s, pattern, formals, module, site, depth, false);
}

static unsigned declared_reasons(const Function *f) {
    unsigned reasons = f->reason_mask;
    if (f->outcomes & NONE) reasons |= ABSENT_MASK;
    if ((f->outcomes & ERROR) && !outcome_row_family_count(f->outcome_row, ERROR)) reasons |= ERROR_MASK;
    if ((f->outcomes & PANIC) && !outcome_row_family_count(f->outcome_row, PANIC)) reasons |= PANIC_MASK;
    return reasons;
}

static void enter_function(Inference *s, PrincipalScope *scope) {
    if (!s->program->contexts) {
        scope->in_context = true;
        return;
    }
    const PrincipalScope *caller = scope->parent;
    scope->in_context = caller && caller->in_context;
    scope->context = caller && (scope->in_context || caller->handler_context_known) ? caller->context : NULL;
    if (!scope->in_context || caller->function)
        scope->context = function_context(s->program, scope->function, scope->context);
    scope->entered = scope->context;
    scope->handler_context_known = scope->in_context || (caller && caller->handler_context_known);
    unsigned reasons = entry_reasons(s->program, scope->function, scope->context, scope->in_context);
    if (!reasons) return;
    type_effect_open(s->solver, scope->effects, scope->in_context ? 0 : reasons);
    if (scope->in_context) type_reason_defer(s->solver, scope->effects, reasons);
}

static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent,
                               unsigned depth, const TypeTermId *captures, const bool *capture_writable) {
    return infer_function_bound(s, f, parent, depth, captures, capture_writable, NULL, 0);
}

static unsigned infer_function_bound(Inference *s, Function *f, const PrincipalScope *parent,
                                     unsigned depth, const TypeTermId *captures, const bool *capture_writable,
                                     const TypeTermId *explicit_formals, unsigned explicit_count) {
    if (depth >= PRINCIPAL_DEPTH) error(f->name, "principal inference nesting limit reached");
    Node *body = function_body(s->program, f)->a;
    Record *constructed = is_constructor(f) ? f->receiver : NULL;
    if (constructed && ((constructed->application && !generic_record(constructed)) || constructed->base ||
        constructed->invariants || constructed->capability || constructed->view_of || constructed->pool ||
        constructed->links || constructed->count > MAX_ARGS))
        unsupported(f->name, "this constructor receiver in principal inference");
    Record *outputs = record(f->result);
    if (!outputs || !outputs->tuple || !outputs->count || !outputs->fields[0].name) outputs = NULL;
    uint64_t dimensions;
    if (!supported_principal_scheme(f, &dimensions) ||
        (f->result && f->result != VOID && !principal_atom(f->result) && !callable_view_rule(f->result)) ||
        (!captures && f->captures) || (f->result_names && !outputs) ||
        (f->constraint && (f->constraint->settings || f->constraint->mocks)) ||
        f->count > MAX_ARGS)
        unsupported(f->name, "this declaration in principal inference");
    TypeTermId *cycle = allocate(sizeof(*cycle));
    PrincipalScope scope = {.function = f, .parent = parent, .cycle = cycle, .dimensions = dimensions,
                            .context = parent ? parent->context : s->context,
                            .contextual = parent ? parent->contextual : s->program->contexts && f != s->root,
                            .handler_context_known = parent ? parent->handler_context_known : s->concrete && f == s->root,
                            .effects = type_effect_row(s->solver, f->name)};
    scope.outcomes = scope.effects;
    enter_function(s, &scope);
    if (f->constraint && f->constraint->effects)
        type_effect_limit(s->solver, scope.effects, f->constraint->allowed, f->constraint->effects);
    if (f->result || f->outcomes || (f->scheme && f->scheme->result)) {
        type_signature_outcomes(s->solver, scope.effects, declared_reasons(f), f->outcome_row, f->name);
    }
    // Resource ceilings are checked after specialization and final frame/heap
    // analysis. They contribute conditional outcomes, not unconditional ones;
    // a proved guard can disappear and a remaining guard must be checked by
    // the ordinary compilation pipeline against the declared outcome bound.
    if (f->heap) type_reason_defer(s->solver, scope.effects, 1u << E_MEMORY);
    if (f->stack) type_reason_defer(s->solver, scope.effects, 1u << P_STACK);
    if (f->recursion) type_reason_defer(s->solver, scope.effects,
                                      1u << (f->reason_mask & (1u << E_DEEP) ? E_DEEP : P_DEPTH));

    int visible = f->count - f->captures;
    TypeTermId formals[MAX_ARGS];
    if (explicit_count && (!f->scheme || explicit_count > f->scheme->count))
        fatal("invalid explicit constructor formals");
    if (f->scheme) {
        scope.formals = formals;
        for (unsigned j = 0; j < f->scheme->count; ++j) {
            Formal *formal = &f->scheme->formals[j];
            formals[j] = j < explicit_count ? explicit_formals[j] : type_variable(s->solver, formal->name);
            if (!(dimensions & (UINT64_C(1) << j)))
                principal_bound(s, formals[j], formal->bound, formal->name, depth);
        }
    }
    for (int j = 0; j < f->count; ++j) {
        Param *a = &f->params[j];
        if ((a->type && !a->atomic && !principal_atom(a->type) && !callable_view_rule(list_leaf(a->type)) &&
             !(record(a->type) && record(a->type)->callable)) ||
            (a->reference && !(a->captured && captures && !capture_writable)))
            unsupported(a->name, "this parameter in principal inference");
        const TypePattern pattern = f->scheme ? f->scheme->parameters[j] : (TypePattern){0};
        if (j >= visible) scope.parameters[j] = captures[j - visible];
        else if (pattern.variable) scope.parameters[j] = generic_layout(s->solver, pattern.variable, formals, a->name);
        else if (pattern.application) {
            // A mutable ordinary method owns its receiver storage for the
            // call. Its nominal type arguments stay invariant, while the
            // field projection must reflect this receiver's local rights.
            bool writable_receiver = !j && instance_method(f) &&
                (updates_receiver(f) || (!f->member && !linear(f->receiver->type) && !f->receiver->view_of));
            scope.parameters[j] = generic_application_rights(s, pattern.application, formals,
                                                                  f->module, a->name, depth, writable_receiver);
        }
        else if (pattern.rule && pattern.rule->kind == CALLABLE)
            scope.parameters[j] = callable_shape_formals(s, pattern.rule, f->module, a->name, depth + 1, f->scheme ? formals : NULL);
        else if (pattern.rule) {
            scope.parameters[j] = type_variable(s->solver, a->name);
            principal_bound(s, scope.parameters[j], pattern.rule, a->name, depth);
        }
        else if (a->atomic) scope.parameters[j] = type_atom(s->solver, ATOMIC_REF, a->name);
        else if (a->type) scope.parameters[j] = concrete_shape(s, a->type, f->module, a->name, depth + 1);
        else scope.parameters[j] = type_variable(s->solver, a->name);
        if (a->rest == POSITIONAL_REST || a->rest == KEYWORD_REST)
            type_require_subtype(s->solver, scope.parameters[j],
                                 type_rest_tuple(s->solver, a->rest == KEYWORD_REST, a->name), a->name);
        if (a->shape) {
            TypeTermId dimension = a->shape & SHAPE_VARIABLE ? formals[a->shape & ~SHAPE_VARIABLE] :
                type_size(s->solver, a->shape, a->name);
            scope.parameters[j] = string(a->type) ? type_fixed_text(s->solver, a->type, dimension, a->name) :
                type_fixed_list(s->solver, scope.parameters[j], dimension, a->name);
        }
    }
    const FlowBinding *receiver_fields = NULL;
    if (f->parallel && (f->parallel->flags & PAR_REDUCE) && f->parallel->output &&
        visible && is(f->params[visible - 1].name, f->parallel->output->text)) {
        // A worker's final argument is its private accumulator, initialized
        // by the scheduler. Unlike ordinary parameters this binding changes.
        FlowBinding *binding = allocate(sizeof(*binding));
        *binding = (FlowBinding){.name = f->parallel->output, .type = scope.parameters[visible - 1],
                                 .writable = true};
        receiver_fields = binding;
    }
    if (capture_writable) {
        for (int j = 0; j < f->captures; ++j) {
            FlowBinding *capture = allocate(sizeof(*capture));
            *capture = (FlowBinding){.name = f->params[visible + j].name, .type = captures[j],
                                    .previous = receiver_fields, .writable = capture_writable[j]};
            receiver_fields = capture;
        }
    }
    if (constructed) {
        scope.constructor_result = generic_record(constructed) ?
            generic_application_rights(s, receiver_pattern(constructed), formals, f->module, f->name, depth + 1, true) :
            concrete_shape(s, constructed->type, f->module, f->name, depth + 1);
        Token *self_name = constructed->self;
        if (!self_name) {
            // Standalone principal reporting precedes concrete record
            // preparation, so its synthetic receiver does not exist yet.
            self_name = allocate(sizeof(*self_name));
            *self_name = *f->name;
            self_name->text = "this";
            self_name->length = 4;
        }
        FlowBinding *self = allocate(sizeof(*self));
        *self = (FlowBinding){.name = self_name, .type = scope.constructor_result,
                              .previous = receiver_fields, .writable = true};
        receiver_fields = self;
        for (int j = 0; j < constructed->count; ++j) {
            Field *field = &constructed->fields[j];
            if (scope_parameter(f, field->name) >= 0 ||
                (private_name(field->name) && field->scope != f->module)) continue;
            if (field->merged || (!principal_atom(field->type) && !open_type(field->type)))
                unsupported(field->name, "this constructor field in principal inference");
            TypeTermId storage = generic_component(s, field->type, f->module, field->name, depth + 1, scope.formals);
            if (field->shape) {
                TypeTermId dimension = field->shape & SHAPE_VARIABLE ? formals[field->shape & ~SHAPE_VARIABLE] :
                    type_size(s->solver, field->shape, field->name);
                storage = string(field->type) ? type_fixed_text(s->solver, field->type, dimension, field->name) :
                    type_fixed_record_list(s->solver, storage, dimension, field->name);
            }
            FlowBinding *binding = allocate(sizeof(*binding));
            *binding = (FlowBinding){.name = field->name, .type = storage, .previous = receiver_fields,
                                     .writable = true};
            receiver_fields = binding;
        }
    }
    if (instance_method(f) && updates_receiver(f) && f->count) {
        for (int j = 0; j < f->receiver->count; ++j) {
            Field *field = &f->receiver->fields[j];
            if (scope_parameter(f, field->name) >= 0 || field->shape || !principal_atom(field->type) ||
                (private_name(field->name) && field->scope != f->module)) continue;
            bool writable = !constant_name(field->name);
            unsigned storage = type_variable(s->solver, field->name);
            unsigned access = type_field(s->solver, field->name, f->module, storage, writable);
            type_require_subtype(s->solver, scope.parameters[0], access, field->name);
            FlowBinding *binding = allocate(sizeof(*binding));
            *binding = (FlowBinding){.name = field->name, .type = storage, .previous = receiver_fields,
                                     .writable = writable};
            receiver_fields = binding;
        }
    }
    if (outputs) {
        if (outputs->count > MAX_ARGS) error(f->name, "too many named result fields");
        scope.all_outputs = named_output_mask((unsigned)outputs->count);
        scope.output_result = concrete_shape(s, f->result, f->module, f->name, depth + 1);
        for (int j = 0; j < outputs->count; ++j) {
            Token *name = f->result_names ? f->result_names[j] : outputs->fields[j].name;
            if (is(name, "result") || scope_parameter(f, name) >= 0)
                error(name, "named result conflicts with a binding");
            FlowBinding *binding = allocate(sizeof(*binding));
            *binding = (FlowBinding){.name = name, .type = concrete_shape(s, outputs->fields[j].type, f->module, name, depth + 1),
                                     .previous = receiver_fields, .writable = true, .output = (uint8_t)(j + 1)};
            receiver_fields = binding;
        }
    }
    scope.locals = receiver_fields;
    PrincipalExit early_return = {0};
    scope.early_return = &early_return;
    SymbolicDriver driver = {.inference = s, .scope = scope};
    for (Node *clause = f->contracts; clause; clause = clause->next)
        if (is(clause->token, "requires")) symbolic_predicate_clause(&driver, receiver_fields, clause, P_PRE, depth);
    ResultFlow flow = collect_flow(&symbolic_driver, &driver, f, receiver_fields, body, depth, 0);
    if (!flow.valid) unsupported(f->name, "this return flow in principal inference");
    if (!flow.complete && (outputs || constructed)) {
        merge_result(&symbolic_driver, &driver, &flow, symbolic_bare_result(&driver, f->name), f->name);
        flow.complete = true;
    }
    if (!flow.complete) {
        if ((f->result && f->result != VOID) || (f->scheme && f->scheme->result))
            unsupported(f->name, "a missing return path in principal inference");
        TypeTermId empty = type_atom(s->solver, VOID, f->name);
        if (flow.returned) type_require_subtype(s->solver, flow.result, empty, f->name);
        flow.result = empty;
    } else if (!flow.returned) {
        flow.result = type_atom(s->solver, NEVER, f->name);
    }
    if (early_return.used) {
        type_require_subtype(s->solver, flow.result, early_return.result, f->name);
        flow.result = early_return.result;
    }
    const TypeTerm *returned = type_term(s->solver, flow.result);
    bool returns_success = returned->kind != ATOM_SHAPE || returned->atom != NEVER;
    if (constructed) {
        type_require_subtype(s->solver, flow.result, scope.constructor_result, f->name);
        flow.result = scope.constructor_result;
    } else if (f->result || (f->scheme && f->scheme->result)) {
        TypeTermId declared;
        if (f->result) declared = concrete_shape(s, f->result, f->module, f->name, depth + 1);
        else if (f->scheme->result & TYPE_VARIABLE)
            declared = generic_layout(s->solver, f->scheme->result, formals, f->name);
        else declared = generic_application(s, f->scheme->result, formals, f->module, f->name, depth + 1);
        quantity_conversion_effect(s->solver, flow.result, declared, scope.effects);
        type_require_subtype(s->solver, flow.result, declared, f->name);
        flow.result = declared;
    }
    if (returns_success) {
        driver.scope.post_result = flow.result;
        if (outputs) driver.scope.assigned_outputs = driver.scope.all_outputs;
        for (Node *clause = f->contracts; clause; clause = clause->next)
            if (is(clause->token, "ensures")) symbolic_predicate_clause(&driver, (outputs || constructed) ? receiver_fields : NULL, clause, P_POST, depth);
    }
    if (*cycle) {
        type_require_subtype(s->solver, flow.result, type_term(s->solver, *cycle)->result, f->name);
    } else *cycle = type_function(s->solver, scope.parameters, (unsigned)visible, flow.result, scope.effects, f->name);
    return *cycle;
}

Function *principal_select(Program *p, const char *name) {
    Function *f = find_function(p, name, NULL);
    if (!f) fatal("no function '%s' for principal inference", name);
    return f;
}

static TypeTermId generic_component(Inference *s, Type type, Module *scope, Token *site, unsigned depth,
                                      const TypeTermId *formals) {
    if (!open_type(type)) return concrete_shape(s, type, scope, site, depth);
    if (!formals) unsupported(site, "an unbound generic type in principal inference");
    if (generic_variable(type, MAX_ARGS)) return generic_layout(s->solver, type, formals, site);
    return generic_application(s, type, formals, scope, site, depth);
}

static TypeTermId callable_shape_formals(Inference *s, const TypeRule *view, Module *scope, Token *site, unsigned depth,
                                         const TypeTermId *formals) {
    if (depth >= PRINCIPAL_DEPTH) error(site, "principal callable type nesting limit reached");
    Function *signature = view->members->signature;
    if (!signature->result || signature->count > MAX_ARGS)
        unsupported(site, "this function view signature in principal inference");
    TypeTermId params[MAX_ARGS];
    for (int j = 0; j < signature->count; ++j) {
        Param *param = &signature->params[j];
        if (!param->type || param->value || param->reference || param->rest || param->atomic)
            unsupported(site, "this function view parameter in principal inference");
        params[j] = generic_component(s, param->type, scope, site, depth + 1, formals);
    }
    TypeTermId result = generic_component(s, signature->result, scope, site, depth + 1, formals);
    EffectRowId effects = type_effect_row(s->solver, site);
    contract_reasons(s, effects, signature, site);
    if (signature->constraint && signature->constraint->effects)
        type_effect_limit(s->solver, effects, signature->constraint->allowed, site);
    TypeTermId value = type_function(s->solver, params, (unsigned)signature->count, result, effects, site);
    type_function_contract(s->solver, value, type_term(s->solver, result)->kind != FUNCTION_SHAPE);
    return value;
}

static TypeTermId callable_shape(Inference *s, const TypeRule *view, Module *scope, Token *site, unsigned depth) {
    return callable_shape_formals(s, view, scope, site, depth, NULL);
}

static TypeTermId concrete_shape(Inference *s, Type type, Module *scope, Token *site, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) error(site, "principal inference concrete type nesting limit reached");
    Type view_type = list_leaf(type);
    TypeRule *view = callable_view_rule(view_type);
    if (view && !view->open) {
        TypeTermId value = callable_shape(s, view, scope, site, depth + 1);
        type_function_nominal(s->solver, value, view_type);
        for (unsigned levels = list_depth(type); levels; --levels)
            value = type_freeze_shape(s->solver, type_list_shape(s->solver, value, site), site);
        return value;
    }
    Record *pending = record(type);
    if (pending && pending->type == type && pending->worker && !pending->scoped_worker) {
        Instance *worker = pending->worker;
        TypeTermId args[MAX_ARGS];
        if (worker->function->count > MAX_ARGS) unsupported(site, "this worker signature in principal inference");
        for (int j = 0; j < worker->function->count; ++j) args[j] = type_atom(s->solver, worker->args[j], site);
        TypeTermId result = concrete_shape(s, worker->result, scope, site, depth + 1);
        EffectRowId effects = type_effect_row(s->solver, site);
        type_reason_defer(s->solver, effects, worker->reason_mask & ~(worker->typed_return_mask & ~worker->legacy_custom_mask));
        type_effect_add(s->solver, effects, worker->effects, worker->active);
        OutcomeRow row = worker->outcome_result.count ? worker->outcome_result : worker->function->outcome_row;
        for (size_t j = 0; j < row.count; ++j)
            if (row.items[j].payload)
                type_payload_add(s->solver, effects, row.items[j].family,
                    concrete_shape(s, row.items[j].payload, scope, site, depth + 1), site);
        return type_thread_nominal(s->solver, type, worker->function, result, args,
                                  (unsigned)worker->function->count, worker->context, effects, site);
    }
    if (pending && pending->type == type && pending->capability)
        return type_atom(s->solver, type, site);
    bool lazy = pending && pending->application && !pending->application->open &&
                pending->application->model != pending &&
                pending->count != pending->application->model->count;
    if ((principal_atom(type) && !lazy) || type == VOID) return type_atom(s->solver, type, site);
    if (view) unsupported(site, "an unbound generic callable view in principal inference");
    Record *r = record(type);
    if (r && r->type == type && (r->tag_type || r->tuple || r->refinement || r->generator) && !r->capability && !r->view_of &&
        !r->active)
        return type_atom(s->solver, type, site);
    if (r && r == s->program->continuation) return type_atom(s->solver, type, site);
    if (r && r->type == type && r->callable && !context_has_mocks(r->callable_context) &&
        r->count == r->callable->captures && r->count <= MAX_ARGS) {
        TypeTermId captures[MAX_ARGS];
        for (int j = 0; j < r->count; ++j)
            // A move closure stores its mutable captured state by value,
            // but invocation borrows that exact field as a native pointer.
            // Use the same argument representation as concrete call lowering.
            captures[j] = concrete_shape(s, capture_argument_type(r,j), scope, site, depth + 1);
        // This is an existing checked closure record with a known
        // capture layout and creation context. Preserve that nominal
        // witness; never synthesize it using the caller's current context.
        TypeTermId arrow = infer_function(s, r->callable, NULL, depth + 1, captures, NULL);
        type_function_nominal(s->solver, arrow, r->type);
        return remember_callable(s, arrow, r->callable, captures, NULL, r->callable_context != NULL, false);
    }
    if (!r || r->type != type || !r->module || r->count > MAX_ARGS || r->tuple ||
        r->properties || r->inherited || r->base || r->dynamic ||
        (r->application && (record_model(r) == r || r->application->open || r->active)) ||
        r->pool || r->links || r->tag_type || r->callable || r->constrained || r->destroyers)
        unsupported(site, "this concrete argument type in principal inference");
    // A closed generic type can be mentioned before the layout pass has
    // populated its fields. Derive the same projection from its model and
    // exact type arguments; an unmaterialized record is not an empty record.
    if (r->application && r->count != r->application->model->count) {
        const RecordApplication *app = r->application;
        const Scheme *scheme = model_scheme(app->model);
        if (!scheme || scheme->count != app->count || app->count > MAX_ARGS)
            unsupported(site, "this unresolved generic record layout in principal inference");
        TypeTermId args[MAX_ARGS];
        for (unsigned j = 0; j < app->count; ++j) {
            Type arg = app->arguments[j];
            args[j] = arg & SIZE_ARGUMENT ? type_size(s->solver, arg & ~SIZE_ARGUMENT, site) :
                concrete_shape(s, arg, scope, site, depth + 1);
        }
        return generic_projection(s, app->model, args, scope, site, depth + 1, type, true);
    }
    TypeTermId fields[MAX_ARGS];
    unsigned count = 0;
    for (int j = 0; j < r->count; ++j) {
        const Field *field = &r->fields[j];
        if (private_name(field->name) && field->scope != scope) continue;
        if (field->merged || (field->shape && !type_plain_list(field->type) && !string(field->type)))
            unsupported(site, "this concrete record field in principal inference");
        TypeTermId value = concrete_shape(s, field->type, scope, site, depth + 1);
        if (field->shape) {
            TypeTermId dimension = type_size(s->solver, field->shape, site);
            value = string(field->type) ? type_fixed_text(s->solver, field->type, dimension, site) :
                type_fixed_record_list(s->solver, value, dimension, site);
        }
        fields[count++] = type_field(s->solver, field->name, field->scope, value, true);
    }
    return type_record(s->solver, fields, count, type, site);
}

static TypeTermId infer_operator_specialization(void *context, Function *f, const Type *args,
                                                  unsigned count, Token *site) {
    Inference *s = context;
    for (const OperatorSpecialization *slot = s->operators; slot; slot = slot->next)
        if (slot->function == f && slot->count == count &&
            !memcmp(slot->arguments, args, count * sizeof(*args))) return slot->signature;
    if (count > MAX_ARGS || (unsigned)f->count != count)
        unsupported(site, "this operation signature in principal inference");
    OperatorSpecialization *slot = allocate(sizeof(*slot));
    *slot = (OperatorSpecialization){.function = f, .count = count, .next = s->operators};
    Type *copy = allocate(count * sizeof(*copy));
    memcpy(copy, args, count * sizeof(*copy));
    slot->arguments = copy;
    slot->signature = infer_function(s, f, NULL, 0, NULL, NULL);
    s->operators = slot;
    TypeTerm signature = *type_term(s->solver, slot->signature);
    for (unsigned j = 0; j < count; ++j) {
        Type actual = args[j];
        if (!j && instance_method(f) && record(actual) && record(actual)->view_of)
            actual = generic_record(f->receiver) ? record(actual)->view_of->type : f->receiver->type;
        unsigned argument = concrete_shape(s, actual, f->module, site, 0);
        type_require_subtype(s->solver, argument, type_arguments_of(&signature)[j], site);
        if (f->params[j].copy) type_require_copy(s->solver, argument, signature.effects, site);
    }
    return slot->signature;
}

// An unknown higher-order parameter is constrained by each application,
// not by one shared monomorphic instantiation of every known function value.
// Once a lower bound identifies the lexical callable, complete its arguments
// and instantiate its body with fresh formals and the original capture terms.
static bool infer_callable_application(void *context, TypeTermId arrow, TypeTermId application, Token *site) {
    Inference *s = context;
    PrincipalCallable *closure = known_callable(s, arrow);
    if (!closure) return false;
    if (closure->output) {
        TypeTerm call = *type_term(s->solver, application);
        if (!principal_output_arguments(s, type_arguments_of(&call), call.call_arguments, call.count, closure->output_scope)) {
            PrincipalOpenCall *pending = allocate(sizeof(*pending));
            *pending = (PrincipalOpenCall){NULL, application, s->open_calls};
            s->open_calls = pending;
        }
        return true;
    }
    Function *f = closure->function;
    TypeTerm call = *type_term(s->solver, application);
    TypeTermId fresh = closure->called ? infer_function(s, f, NULL, 0, closure->captures, closure->writable) : arrow;
    closure->called = true;
    PrincipalArguments actual = {.effects = call.effects};
    for (unsigned j = 0; j < call.count; ++j) {
        TypeCallArgument arg = call.call_arguments ? call.call_arguments[j] : (TypeCallArgument){.site = site};
        if (arg.spread) {
            for (int k = 0; k < f->count; ++k)
                if (f->params[k].atomic) unsupported(arg.site, "an argument spread on an atomic borrow call");
            unsigned trailing = 0;
            bool exact_trailing = true;
            for (unsigned k = j + 1; k < call.count && exact_trailing; ++k) {
                TypeCallArgument following = call.call_arguments[k];
                if (following.name || following.spread) exact_trailing = false;
                else ++trailing;
            }
            if (put_spread_requirement(s, f, fresh, &actual, type_arguments_of(&call)[j],
                                       arg.site, trailing, exact_trailing)) continue;
            if (s->concrete || type_single_atom(s->solver, type_arguments_of(&call)[j]))
                unsupported(arg.site, "this unresolved higher-order argument spread in principal inference");
            PrincipalOpenCall *pending = allocate(sizeof(*pending));
            *pending = (PrincipalOpenCall){f, application, s->open_calls};
            s->open_calls = pending;
            type_effect_add(s->solver, call.effects, 0, true);
            return true;
        }
        int position = argument_position(f, &actual, arg.name, arg.site);
        if (f->params[position].atomic)
            unsupported(arg.site, "this higher-order atomic argument in principal inference");
        put_term_argument(s, f, fresh, &actual, position, type_arguments_of(&call)[j], arg.name, arg.site, arg.named_spread);
    }
    TypeTermId args[MAX_ARGS];
    unsigned count = finish_term_arguments(s, NULL, f, fresh, &actual, site, args, 0, closure);
    const TypeTerm signature = *type_term(s->solver, fresh);
    for (unsigned j = 0; j < count; ++j)
        type_require_subtype(s->solver, args[j], type_arguments_of(&signature)[j], site);
    type_require_subtype(s->solver, signature.result, call.result, site);
    if (call.view_contract && call.exact_result) {
        TypeTermId actual_result = type_freeze_shape(s->solver, signature.result, site);
        if (type_single_atom(s->solver, actual_result) != NEVER) {
            type_require_subtype(s->solver, actual_result, call.result, site);
            type_require_subtype(s->solver, call.result, actual_result, site);
        }
    }
    type_effect_include(s->solver, signature.effects, call.effects, site);
    return true;
}

static void infer_keyword_fallback(void *context, TypeTermId requirement, Token *site) {
    Inference *s = context;
    PrincipalKeywordFallback *entry = s->keyword_fallbacks;
    while (entry && entry->requirement != requirement) entry = entry->next;
    if (!entry) fatal("missing principal keyword fallback");
    if (!entry->evaluated) {
        Node *fallback = entry->fallback;
        const PrincipalScope *scope = entry->scope;
        if (fallback->kind == RETURN) {
            if (!entry->accepts_return)
                unsupported(fallback->token, "this keyword early return in principal inference");
            TypeTermId value = principal_return_value(s, scope, fallback, entry->depth + 1);
            type_require_subtype(s->solver, value, entry->return_target, fallback->token);
            entry->fallback_result = type_atom(s->solver, NEVER, fallback->token);
        } else if (fallback->kind == BREAK || fallback->kind == CONTINUE) {
            if (!scope->in_loop || scope->contract || scope->in_default)
                error(fallback->token, "loop-control fallback requires an enclosing loop body");
            entry->fallback_result = type_atom(s->solver, NEVER, fallback->token);
        } else entry->fallback_result = expression_type(s, scope, fallback, entry->depth + 1);
        if (scope->early_return && scope->early_return->used) {
            if (!entry->accepts_return)
                unsupported(fallback->token, "this keyword early return in principal inference");
            type_require_subtype(s->solver, scope->early_return->result, entry->return_target, fallback->token);
        }
        entry->evaluated = true;
    }
    TypeTermId result = type_term(s->solver, requirement)->result;
    type_require_subtype(s->solver, entry->fallback_result, result, site);
}

static TypeTermId infer_projection(void *context, Type type, Module *scope, Token *site) {
    return concrete_shape(context, type, scope, site, 0);
}

static void infer_database_operation(void *context, TypeTermId receiver_term, TypeTermId requirement, Token *site) {
    Inference *s = context;
    PrincipalDatabaseCall *call = s->database_calls;
    while (call && call->requirement != requirement) call = call->next;
    if (!call) fatal("missing principal database operation");
    TypeSolver *solver = s->solver;
    unsigned rights=DB_FULL;
    Type schema=UNKNOWN;
    bool protected_source=false;
    const TypeTerm *receiver_shape=type_term(solver,receiver_term);
    bool local=receiver_shape->kind == DATABASE_MEMORY_SHAPE;
    TypeTermId local_schema=local ? receiver_shape->result : 0;
    Type receiver=local ? UNKNOWN : type_single_atom(solver,receiver_term);
    if (!local && !database_principal_layout(receiver, &rights, &schema, &protected_source)) {
        // An ordinary user method may also be named put. The same
        // application terms resolve against its ordinary method signature.
        if (call->kind != PRINCIPAL_DB_PUT)
            unsupported(site, "this database-type selector or transaction receiver in principal inference");
        TypeTermId result = type_method_operation(solver, type_atom(solver, receiver, site), call->arguments, 3,
                                                  call->module, call->name, call->site);
        type_method_read_only(solver, call->read_only);
        type_operator_effect_row(solver, call->effects);
        type_effect_add(solver, call->effects, 0, true);
        type_require_subtype(solver, result, call->result, site);
        return;
    }
    if (call->kind == PRINCIPAL_DB_ONLY || call->kind == PRINCIPAL_DB_RESTRICT) {
        if (local) unsupported(site,"this local database capability projection in principal inference");
        Type result=call->kind == PRINCIPAL_DB_ONLY ? database_principal_only(receiver) : database_principal_restrict(receiver);
        if (!result) error(site,"operation not permitted by this capability");
        if (call->kind == PRINCIPAL_DB_RESTRICT && rights == DB_FILTERED) {
            type_effect_add(solver,call->effects,1u << EFFECT_ALLOC,false);
            type_reason_add(solver,call->effects,(1u << E_MEMORY) | (1u << E_DENIED));
        }
        type_require_subtype(solver,type_atom(solver,result,site),call->result,site);
        return;
    }
    if (call->kind == PRINCIPAL_DB_GET) {
        if (rights != DB_FULL && rights != DB_TX && rights != DB_READER && rights != DB_FILTERED)
            error(site, "get with a row type requires a database or reader capability");
        database_principal_row(site, call->row);
        if (schema && schema != call->row) error(site, "memory database row type mismatch");
        if (local) {
            TypeTermId row=type_atom(solver,call->row,site);
            type_require_subtype(solver,row,local_schema,site);
            type_require_same(solver,row,local_schema,site);
        }
        type_require_subtype(solver, call->arguments[0], type_atom(solver, I32, site), site);
        if (protected_source) {
            // A protected get is only a capability projection, not a row
            // read. The only permitted opening operation remains fallible.
            Type handle = database_principal_protected_handle(receiver);
            if (!handle) unsupported(site, "this unresolved protected database capability in principal inference");
            type_require_subtype(solver, type_atom(solver, handle, site), call->result, site);
            if (s->program->contexts) type_reason_defer(solver, call->effects, 1u << E_BUDGET);
        } else {
            type_require_subtype(solver, type_atom(solver, call->row, site), call->result, site);
            type_effect_add(solver, call->effects, 1u << EFFECT_DB_READ, false);
            type_reason_add(solver, call->effects, (1u << E_DENIED) | ABSENT_MASK);
        }
        return;
    }
    if (rights != DB_FULL && rights != DB_TX) error(site, "operation not permitted by this capability");
    if (protected_source) error(site, "protected source does not permit raw writes");
    if (call->kind == PRINCIPAL_DB_TRANSACTION) {
        if (local) unsupported(site,"this local transaction catalog in principal inference");
        Type tx = database_principal_transaction(receiver);
        if (!tx) error(site, "transaction requires an unrestricted database capability");
        TypeTerm body = *type_term(solver, call->body);
        type_require_subtype(solver, type_atom(solver, tx, site), type_arguments_of(&body)[0], site);
        type_require_subtype(solver, body.result, call->result, site);
        type_effect_include(solver, body.effects, call->effects, site);
        // Begin always allocates; commit and rollback depend on the
        // body's outcome. Concrete checking enforces irreversible-effect
        // restrictions and the lifetime of the transaction capability.
        type_effect_add(solver, call->effects, 1u << EFFECT_ALLOC, true);
        type_reason_add(solver, call->effects, (1u << E_MEMORY) | (1u << E_DENIED));
    } else {
        type_require_subtype(solver, call->arguments[1], type_atom(solver, I32, site), site);
        type_require_database_row(solver, call->arguments[2], site);
        if (schema) type_require_same(solver, call->arguments[2], type_atom(solver, schema, site), site);
        if (local) {
            type_require_subtype(solver,call->arguments[2],local_schema,site);
            type_require_same(solver,call->arguments[2],local_schema,site);
        }
        type_require_subtype(solver, type_atom(solver, VOID, site), call->result, site);
        type_effect_add(solver, call->effects, (1u << EFFECT_ALLOC) | (1u << EFFECT_DB_WRITE), false);
        type_reason_add(solver, call->effects, (1u << E_MEMORY) | (1u << E_DENIED));
    }
}

static void solve_inference(Inference *s, const TypeTerm *type, Token *site) {
    type_infer_overloads(s->solver, infer_operator_specialization, s);
    type_infer_callables(s->solver, infer_callable_application, s);
    type_infer_projections(s->solver, infer_projection, s);
    type_infer_keyword_fallbacks(s->solver, infer_keyword_fallback, s);
    type_infer_database(s->solver, infer_database_operation, s);
    type_solve(s->solver);
    type_check_value_requirements(s->solver);
    if (s->concrete && s->program->has_typed_failures) type_close_payload_bindings(s->solver, type->result);
    if (s->concrete)
        for (const PrincipalKeywordFallback *entry = s->keyword_fallbacks; entry; entry = entry->next)
            if (!type_term(s->solver, entry->requirement)->indexed)
                unsupported(entry->fallback->token, "an unresolved keyword fallback in principal inference");
    if (s->cyclic && !type_result_seeded(s->solver, type->result, type_arguments_of(type), type->count))
        error(site, "recursive principal inference needs a result grounded in a parameter or concrete type");
}

typedef struct ClosureSeed {
    Function *function;
    const Param *params;
    Type types[MAX_ARGS];
    struct ClosureSeed *nested[MAX_ARGS], *parent;
    TypeTermId arrow;
    EffectRowId latent_row;
    int count;
    bool latent;
} ClosureSeed;

/* The layout of a captured lexical callable depends on its captures, not
 * the argument types at which its arrow has already been applied. Prepare
 * the complete nested layout tree first, without creating nominal records
 * for constraints that may still be rejected. */
static bool principal_closure_plan(Inference *s, TypeTermId result, ClosureSeed *seed,
                                   ClosureSeed *parent, unsigned depth, Context *context) {
    TypeTermId arrow;
    if (depth >= PRINCIPAL_DEPTH || !type_unique_function_lower(s->solver, result, &arrow)) return false;
    for (ClosureSeed *at = parent; at; at = at->parent)
        if (at->arrow == arrow) return false;
    PrincipalCallable *entry = known_callable(s, arrow);
    if (!entry || entry->output || entry->contextual || (context && !entry->root_context) ||
        (!parent && entry->called) || !entry->function) return false;
    Function *f = entry->function;
    Function *original = f->owner ? lambda_function(f->module, f->start) : f;
    int count = f->captures;
    if (count > MAX_ARGS || (count && !entry->captures)) return false;
    seed->function = original;
    seed->params = count ? f->params + f->count - count : NULL;
    seed->count = count;
    seed->arrow = arrow;
    seed->parent = parent;
    seed->latent = true;
    seed->latent_row = type_term(s->solver, arrow)->effects;
    for (int j = 0; j < count; ++j) {
        TypeTermId capture = entry->captures[j];
        Type type = type_single_atom(s->solver, capture);
        // A mutable non-move capture requires a caller-backed pointer,
        // not an owned record field guessed by the principal layout.
        if (!original->captures_resolved && !f->moves_captures &&
            lambda_capture_written(original, seed->params[j].name, true)) return false;
        if (!type) {
            if (seed->params[j].reference) return false;
            ClosureSeed *nested = allocate(sizeof(*nested));
            if (!principal_closure_plan(s, capture, nested, seed, depth + 1, context)) return false;
            seed->nested[j] = nested;
            continue;
        }
        if (type == VOID || type == NEVER || open_type(type)) return false;
        if (original->captures_resolved && seed->params[j].reference) {
            if (!f->moves_captures || !pointer_type(type)) return false;
            type = pointee(type);
        }
        seed->types[j] = type;
    }
    return true;
}

static bool principal_closure_seed(Inference *s, TypeTermId result, Context *context, ClosureSeed *seed) {
    // Within the root specialization the actual creation context is
    // known. A nested call may receive a trimmed or replaced context,
    // so a non-null context is materialized only for root-created values.
    return principal_closure_plan(s, result, seed, NULL, 0, context);
}

static Type materialize_closure_plan(Inference *s, ClosureSeed *seed, Context *context) {
    for (int j = 0; j < seed->count; ++j)
        if (seed->nested[j]) seed->types[j] = materialize_closure_plan(s, seed->nested[j], context);
    Record *nominal = closure_record_layout(seed->function, context, seed->params, seed->types, seed->count);
    type_function_nominal(s->solver, seed->arrow, nominal->type);
    return nominal->type;
}

static Type call_shape(Program *p, Function *f, const Type *args, const Type *size_inputs,
                       Context *context, TypeSolver *solver, bool *recursive, PrincipalThreadSeed *thread) {
    Inference s = {.solver = solver, .program = p, .root = f, .context = context, .concrete = true};
    const PrincipalScope instance = {.context = context, .in_context = true, .handler_context_known = true};
    TypeTermId captures[MAX_ARGS];
    int visible = f->count - f->captures;
    for (int j = 0; j < f->captures; ++j) {
        Token *site = f->params[visible + j].name;
        captures[j] = concrete_shape(&s, args[visible + j], f->module, site, 0);
    }
    TypeTerm scheme = *type_term(s.solver, infer_function(&s, f, &instance, 0,
                                                        f->captures ? captures : NULL, NULL));
    Type bindings[MAX_ARGS] = {0};
    for (unsigned j = 0; j < scheme.count; ++j) {
        Token *site = f->params[j].name;
        Type actual_type = args[j];
        // A dispatched method receives a view packet, then opens the
        // concrete receiver. Infer its body against that receiver, not the
        // interface contract of the caller's packet.
        if (!j && instance_method(f) && record(actual_type) && record(actual_type)->view_of)
            actual_type = generic_record(f->receiver) ? record(actual_type)->view_of->type : f->receiver->type;
        unsigned bound = type_arguments_of(&scheme)[j];
        // The adapter's declared receiver is the exact lexical closure
        // opened by dispatch. Do not infer its body a second time merely
        // to compare an independently constructed copy of its own arrow.
        bool lexical_receiver = !j && instance_method(f) && f->receiver->callable &&
                               actual_type == f->params[j].type;
        TypeTermId actual = lexical_receiver ? bound :
            f->params[j].atomic && actual_type == ATOMIC_REF ? type_atom(s.solver, ATOMIC_REF, site) :
                                                                            concrete_shape(&s, actual_type, f->module, site, 0);
        if (f->params[j].shape) {
            uint32_t length = f->params[j].shape;
            if (length & SHAPE_VARIABLE) {
                unsigned index = length & ~SHAPE_VARIABLE;
                if (!size_inputs || !(size_inputs[index] & SIZE_ARGUMENT))
                    unsupported(site, "an unresolved fixed-array specialization size in principal inference");
                length = size_inputs[index] & ~SIZE_ARGUMENT;
            }
            TypeTermId dimension = type_size(s.solver, length, site);
            actual = string(args[j]) ? type_fixed_text(s.solver, args[j], dimension, site) :
                type_fixed_list(s.solver, actual, dimension, site);
        }
        type_require_subtype(s.solver, actual, bound, site);
        if (f->scheme && f->scheme->parameters[j].variable) {
            Type template = f->scheme->parameters[j].variable;
            unsigned id = variable_index(template);
            if (list_depth(template) > list_depth(args[j]))
                error(site, "generic argument has too few list levels");
            Type binding = match_parameter(template, args[j]);
            if (bindings[id] && bindings[id] != binding)
                error(site, "generic '%s' requires the same type for every argument", f->scheme->formals[id].name->text);
            bindings[id] = binding;
            type_require_subtype(s.solver, bound, actual, site);
        }
    }
    solve_inference(&s, &scheme, f->name);
    ClosureSeed closure = {0};
    bool materialize_closure = principal_closure_seed(&s, scheme.result, context, &closure);
    type_check_rules(s.solver, true);
    type_check_operators(s.solver, materialize_closure && closure.latent, closure.latent_row);
    type_check_indexes(s.solver, true, materialize_closure && closure.latent, closure.latent_row);
    type_check_stores(s.solver, true, materialize_closure && closure.latent, closure.latent_row);
    type_check_same(s.solver, true);
    type_check_literals(s.solver, true);
    if (materialize_closure) (void)materialize_closure_plan(&s, &closure, context);
    if (recursive) *recursive = s.cyclic;
    Type result = type_result_representation(s.solver, scheme.result, f->name);
    if (!result && thread && !s.cyclic && !p->cpu_regions) {
        PrincipalThreadSeed candidate = {0};
        if (type_thread_result_seed(s.solver, scheme.result, f->name, &candidate)) {
            Function *worker = candidate.worker;
            bool exact = worker != f && !worker->receiver && !worker->captures && !worker->targets &&
                !worker->constraint && !(worker->scheme && worker->scheme->dimensions);
            for (unsigned j = 0; exact && j < candidate.count; ++j) {
                if (worker->params[j].atomic && candidate.args[j] == ATOMIC_REF && candidate.global_atomics) continue;
                if (worker->params[j].atomic || worker->params[j].reference || candidate.args[j] == ATOMIC_REF ||
                    pointer_type(candidate.args[j]) || borrowed_record(candidate.args[j])) exact = false;
            }
            if (exact) *thread = candidate;
        }
    }
    remember_closed_summary(&s, f, args, context, result, scheme.effects);
    return result;
}

void principal_check_call(Program *p, Function *f, const Type *args, const Type *bindings, Context *context) {
    (void)call_shape(p, f, args, bindings, context, type_solver(), NULL, NULL);
}

typedef struct {
    Program *program;
    Function *function;
    const Type *args, *sizes;
    Context *context;
    bool *recursive;
    PrincipalThreadSeed *thread;
} ResultSeed;

static Type solve_result_seed(TypeSolver *solver, void *context) {
    const ResultSeed *seed = context;
    return call_shape(seed->program, seed->function, seed->args, seed->sizes, seed->context, solver, seed->recursive, seed->thread);
}

typedef struct SummaryDependency {
    Function *function;
    struct SummaryDependency *next;
} SummaryDependency;

typedef struct SummaryFrame {
    Function *function;
    SummaryDependency *pending;
    struct SummaryFrame *parent;
} SummaryFrame;

static void scan_summary_calls(Program *p, Function *f, Node *nodes, SummaryDependency **list, unsigned depth) {
    if (depth >= 4 * MAX_DEPTH) return;
    for (Node *n = nodes; n; n = n->next) {
        if (n->kind == CALL || n->kind == METHOD) {
            // A direct name may be shadowed by a local; an over-approximated
            // dependency only schedules an unnecessary independent summary.
            Function *callee = plain_call(f, NULL, n);
            if (callee && closed_summary_declaration(p, callee) &&
                !callee->principal_summary && !callee->principal_summary_tried) {
                SummaryDependency *entry = allocate(sizeof(*entry));
                *entry = (SummaryDependency){callee, *list};
                *list = entry;
            }
        }
        Node *children[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        for (unsigned j = 0; j < sizeof(children) / sizeof(*children); ++j)
            if (children[j]) scan_summary_calls(p, f, children[j], list, depth + 1);
    }
}

static SummaryFrame *summary_frame(Program *p, Function *f, SummaryFrame *parent) {
    SummaryFrame *frame = allocate(sizeof(*frame));
    *frame = (SummaryFrame){.function = f, .parent = parent};
    f->principal_summary_visiting = true;
    scan_summary_calls(p, f, function_body(p, f), &frame->pending, 0);
    scan_summary_calls(p, f, f->contracts, &frame->pending, 0);
    return frame;
}

static void try_closed_summary(Program *p, Function *f) {
    Type args[MAX_ARGS];
    for (int j = 0; j < f->count; ++j) args[j] = f->params[j].type;
    Failure *failure = allocate(sizeof(*failure));
    Failure *previous = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(previous);
        if (!failure->location.source) fatal("%s", failure->message);
        return;
    }
    ResultSeed seed = {p, f, args, NULL, NULL, NULL, NULL};
    (void)type_solver_with_local(solve_result_seed, &seed);
    catch_errors(previous);
}

static void prepare_closed_summaries(Program *p, Function *root) {
    // A long acyclic source call graph should not consume the structural
    // nesting budget or one giant type graph. Work bottom-up, each solver
    // seeing fresh instances of already solved closed scalar schemes.
    // Cyclic or non-closed dependencies retain ordinary constraint solving.
    SummaryFrame *frame = summary_frame(p, root, NULL);
    while (frame) {
        if (frame->pending) {
            Function *callee = frame->pending->function;
            frame->pending = frame->pending->next;
            if (!callee->principal_summary && !callee->principal_summary_tried &&
                !callee->principal_summary_visiting)
                frame = summary_frame(p, callee, frame);
            continue;
        }
        Function *f = frame->function;
        f->principal_summary_visiting = false;
        f->principal_summary_tried = true;
        if (!f->principal_summary) try_closed_summary(p, f);
        frame = frame->parent;
    }
}

Type principal_result_seed(Program *p, Function *f, const Type *args, const Type *size_inputs,
                           Context *context, bool *recursive, const char **gap, PrincipalThreadSeed *thread) {
    *recursive = false;
    if (thread) *thread = (PrincipalThreadSeed){0};
    if (gap) *gap = NULL;
    if (p->skip_type_seed || (f->constraint && f->constraint->mock_original) ||
        f->implicit || f->test || f->result || (f->scheme && f->scheme->result)) {
        if (gap) *gap = p->skip_type_seed ? "disabled by --no-type-seed" :
            "declaration outside the current principal result inference";
        return UNKNOWN;
    }
    if (f->principal_summary && closed_summary_arguments(p, f, args, context))
        return f->principal_summary->result;
    Failure *failure = allocate(sizeof(*failure));
    Failure *previous = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(previous);
        if (thread) *thread = (PrincipalThreadSeed){0};
        if (!failure->location.source) fatal("%s", failure->message);
        if (!f->principal_summary_tried && closed_summary_arguments(p, f, args, context) &&
            (strstr(failure->message, "principal inference nesting limit") ||
             strstr(failure->message, "type solver term limit") ||
             strstr(failure->message, "type solver constraint limit"))) {
            prepare_closed_summaries(p, f);
            if (f->principal_summary) return f->principal_summary->result;
        }
        if (gap) *gap = format("%s:%u: %s", failure->location.source->path,
                               failure->location.line, failure->message);
        *recursive = false;
        return UNKNOWN;
    }
    ResultSeed seed = {p, f, args, size_inputs, context, recursive, thread};
    Type result = type_solver_with_local(solve_result_seed, &seed);
    catch_errors(previous);
    if (!result && gap && (!thread || !thread->worker)) *gap = "principal constraints do not resolve a concrete result representation";
    return result;
}

static void print_dimension(const Inference *s, const DimensionExpression *expr) {
    switch (expr->kind) {
    case DIMENSION_LITERAL: printf("%d", (int32_t)expr->bits); break;
    case DIMENSION_FORMAL: print_shape(s, expr->formal); break;
    case DIMENSION_UNARY:
        printf("%s(", operator_name(expr->op));
        print_dimension(s, expr->left);
        printf(")");
        break;
    case DIMENSION_BINARY:
        printf("(");
        print_dimension(s, expr->left);
        printf(" %s ", operator_name(expr->op));
        print_dimension(s, expr->right);
        printf(")");
        break;
    }
}

typedef enum { FAILS_HERE, FAILS_AFTER_PROOF, FAILS_IN_TASKS } FailureLine;

static bool printed_on(FailureLine line, PrincipalReasons arrival) {
    if (line == FAILS_IN_TASKS) return arrival.left;
    return line == FAILS_HERE ? arrival.known : arrival.deferred && !arrival.known;
}

static void print_failures(const Inference *s, EffectRowId row, FailureLine line) {
    const char *const headings[] = {"reasons", "deferred reasons", "reasons left to the scheduler"};
    unsigned codes = line == FAILS_HERE ? type_reasons(s->solver, row) & ~ABSENT_MASK :
                     line == FAILS_IN_TASKS ? type_left_reasons(s->solver, row) : type_deferred_reasons(s->solver, row);
    const TypeOutcomeTerm *payloads = type_payloads(s->solver, row);
    bool any = codes != 0;
    for (const TypeOutcomeTerm *item = payloads; item; item = item->next) any |= printed_on(line, item->arrival);
    if (!any) return;
    printf("  %s", headings[line]);
    for (Reason code = P_OVERFLOW; code < R_ABSENT; ++code)
        if (codes & (1u << code)) printf(" %s(%s)", code < P_COUNT ? "panic" : "err", reason_name(code));
    if (codes & ABSENT_MASK) printf(" none");
    for (const TypeOutcomeTerm *item = payloads; item; item = item->next) {
        Type exact = type_single_atom(s->solver, item->payload);
        bool printed = !printed_on(line, item->arrival);
        if (exact) for (const TypeOutcomeTerm *prior = payloads; prior != item; prior = prior->next)
            printed |= prior->family == item->family && printed_on(line, prior->arrival) &&
                       type_single_atom(s->solver, prior->payload) == exact;
        if (printed) continue;
        printf(" %s(", item->family == PANIC ? "panic" : "err");
        if (exact) printf("%s", type_string(exact));
        else print_shape(s, item->payload);
        printf(")");
    }
    printf("%s\n", line == FAILS_AFTER_PROOF ? " (requires later proof)" : "");
}

void principal_type(Program *p, const char *name) {
    prepare_atomics(p);
    Function *f = principal_select(p, name);
    Inference inference = {.solver = type_solver(), .program = p};
    Inference *s = &inference;
    const TypeTerm *type = type_term(s->solver, infer_function(s, f, NULL, 0, NULL, NULL));
    solve_inference(s, type, f->name);
    type_check_rules(s->solver, false);
    type_check_indexes(s->solver, false, false, 0);
    type_check_stores(s->solver, false, false, 0);
    type_check_same(s->solver, false);
    printf("%s(", f->name->text);
    for (int j = 0; j < f->count; ++j) {
        printf("%s%s%s: ", j ? ", " : "",
               f->params[j].rest == POSITIONAL_REST ? "..." : f->params[j].rest == KEYWORD_REST ? "..kw " : "",
               f->params[j].name->text);
        if (f->params[j].atomic) printf("atomic %s *", type_string(f->params[j].atomic));
        else print_shape(s, type_arguments_of(type)[j]);
    }
    printf(") -> ");
    print_shape(s, type->result);
    printf("\n");
    for (unsigned i = 0; i < type_edge_count(s->solver); ++i) {
        TypeEdge edge = type_edge(s->solver, i);
        if (type_term(s->solver, edge.lower)->kind != VARIABLE_SHAPE &&
            type_term(s->solver, edge.upper)->kind != VARIABLE_SHAPE)
            continue;
        printf("  ");
        print_shape(s, edge.lower);
        printf(" <: ");
        print_shape(s, edge.upper);
        printf("\n");
    }
    for (const PrincipalOpenCall *call = s->open_calls; call; call = call->next) {
        printf("  deferred spread %s: ", call->function ? call->function->name->text : "print");
        print_shape(s, call->application);
        printf("\n");
    }
    for (const ComputedSize *size = type_computed_sizes(s->solver); size; size = size->next) {
        printf("  size ");
        print_shape(s, size->output);
        printf(" = ");
        print_dimension(s, size->expression);
        printf(" (checked positive integer)\n");
    }
    bool open;
    unsigned effects = type_effects(s->solver, type->effects, &open);
    if (effects || open) {
        printf("  effects");
        for (unsigned j = 0; j < EFFECT_COUNT; ++j)
            if (effects & (1u << j)) printf(" %s", effect_name(j));
        if (open) printf(" ...");
        printf("\n");
    }
    for (const TypeOperation *op = type_operations(s->solver); op; op = op->next) {
        if (op->solved) continue;
        const char *kind = op->intrinsic_call ? "intrinsic" : op->method ? "method" : op->text_conversion ? "text conversion" : (op->cast_target || op->dependent_cast) ? "cast" : op->formatting ? "format" :
                           op->range ? "range" : op->address ? "borrow" : op->predicate_join ? "predicate" :
                           op->join_predicate ? "conditional join" : op->contextual_join ? "contextual join" : (op->generator_sum || op->list_sum) ? "reduction" :
                           op->prefetch ? "prefetch constraint" : op->stream_store ? "stream storage constraint" : op->iteration_write ? "iteration write constraint" : op->disjoint ? "disjoint pointer constraint" : op->label_count ? "goto selector" : op->nullable_choice ? "nullable storage choice" : op->link_presence ? "linked pointer presence proof" : op->quantity_conversion ? "unit conversion" : "operator";
        const char *label_text = op->method ? op->method->text : op->cast_target ? type_string(op->cast_target) : op->quantity_conversion ? unit_name(op->quantity_unit) : op->site->text;
        printf("  %s %s (", kind, label_text);
        print_shape(s, op->left);
        if (op->binary) {
            printf(", ");
            print_shape(s, op->right);
        }
        for (unsigned j = 0; j < op->count; ++j) {
            printf(", ");
            print_shape(s, op->arguments[j]);
        }
        if (op->join_predicate) {
            printf("; predicate ");
            print_shape(s, op->join_predicate - 1);
        }
        printf(") -> ");
        print_shape(s, op->result);
        printf("\n");
    }
    unsigned reasons = type_reasons(s->solver, type->effects);
    unsigned outcomes = families(reasons) | type_payload_families(s->solver, type->effects);
    if (outcomes) {
        printf("  outcomes");
        if (outcomes & NONE) printf(" none");
        if (outcomes & ERROR) printf(" err");
        if (outcomes & PANIC) printf(" panic");
        printf("\n");
    }
    print_failures(s, type->effects, FAILS_HERE);
    print_failures(s, type->effects, FAILS_AFTER_PROOF);
    print_failures(s, type->effects, FAILS_IN_TASKS);
    for (const TypeEquality *same = type_equalities(s->solver); same; same = same->next) {
        printf("  same ");
        print_shape(s, same->edge.lower);
        printf(" = ");
        print_shape(s, same->edge.upper);
        printf("\n");
    }
    for (const TypeStore *store = type_stores(s->solver); store; store = store->next) {
        printf(store->kind == STORE_VIEW_LIST_BORROW ? "  borrow view list " :
               store->kind == STORE_DYNAMIC_BORROW ? "  borrow view " : "  store ");
        print_shape(s, store->edge.lower);
        printf(" into ");
        print_shape(s, store->edge.upper);
        printf("\n");
    }
    for (const TypeValueRequirement *entry = type_value_requirements(s->solver); entry; entry = entry->next) {
        const char *kind = entry->kind == VALUE_DISCARDABLE ? "discardable" :
                           entry->kind == VALUE_ROW_LAYOUT ? "row list" :
                           entry->kind == VALUE_OBSERVABLE ? "observable" :
                           entry->kind == VALUE_OBSERVATION_KEY ? "observation key" : "numeric objective";
        printf("  %s ", kind);
        print_shape(s, entry->value);
        printf("\n");
    }
}
