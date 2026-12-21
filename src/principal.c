#include "principal.h"
#include "check.h"
#include "incremental.h"

#include "type_solver.h"

enum { PRINCIPAL_DEPTH = 64, PRINCIPAL_LOCALS = 8 };

typedef struct Binding {
    Token *name;
    unsigned type;
    const struct Binding *previous;
} Binding;

static const Binding *local_binding(const Binding *binding, Token *name) {
    for (; binding; binding = binding->previous)
        if (is(name, binding->name->text)) return binding;
    return NULL;
}

static bool plain_let(Node *n) {
    return n->kind == ASSIGN && n->mode == 1 && !n->name && !n->type && !n->bound &&
           !n->row_layout && n->a->kind == IDENT && !is(n->a->token, "_");
}

static int parameter_index(Function *f, Token *name) {
    for (int i = 0; i < f->count; ++i)
        if (is(name, f->params[i].name->text)) return i;
    return -1;
}

typedef struct {
    TypeSolver *solver;
    Program *program;
    bool cyclic;
} Inference;

typedef struct PrincipalScope {
    Function *function;
    const struct PrincipalScope *parent;
    const Binding *locals;
    TypeTermId *cycle;
    TypeTermId parameters[TYPE_SOLVER_ARGUMENTS];
} PrincipalScope;

static Function *find_function(Program *p, const char *name, Token *site) {
    Function *f = NULL;
    for (Function *candidate = p->root->functions; candidate; candidate = candidate->next) {
        if (candidate->receiver || candidate->test || !is(candidate->name, name)) continue;
        if (f) error(site ? site : candidate->name, "ambiguous principal inference selection '%s'", name);
        f = candidate;
    }
    return f;
}

/*
 * Resolve only plain calls. Context providers, methods, overloads, constructors
 * and builtins continue to be resolved by the ordinary checker.
 */
static Function *plain_call(Function *caller, const Binding *locals, Node *call) {
    Module *module = caller->module;
    if (call->a->kind != IDENT || call->a->type || module->type_rules) return NULL;
    Token *receiver = call->a->token;
    if (parameter_index(caller, receiver) >= 0 || local_binding(locals, receiver)) return NULL;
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

static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent, unsigned depth);

static TypeTermId named_type(Inference *s, const PrincipalScope *scope, Function *f, Token *site,
                             unsigned depth) {
    for (const PrincipalScope *current = scope; current; current = current->parent) {
        if (current->function != f) continue;
        s->cyclic = true;
        if (!*current->cycle) {
            TypeTermId result = type_variable(s->solver, site);
            *current->cycle = type_function(s->solver, current->parameters,
                                           (unsigned)f->count, result, site);
        }
        return *current->cycle;
    }
    return infer_function(s, f, scope, depth + 1);
}

static unsigned expression_type(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) error(n->token, "principal inference nesting limit reached");
    switch (n->kind) {
    case IDENT: {
        const Binding *local = local_binding(scope->locals, n->token);
        if (local) return local->type;
        int at = parameter_index(scope->function, n->token);
        if (at >= 0) return scope->parameters[at];
        Function *f = resolve(scope->function->module, n->token);
        if (!f || operator_function(f))
            error(n->token, "unknown parameter or local-module function in principal inference");
        return named_type(s, scope, f, n->token, depth);
    }
    case LITERAL:
        if (!is(n->token, "true") && !is(n->token, "false"))
            unsupported(n->token, "this literal in principal inference");
        return type_boolean();
    case FIELD: {
        unsigned receiver = expression_type(s, scope, n->a, depth + 1);
        unsigned result = type_variable(s->solver, n->token);
        TypeTermId field = type_field(s->solver, n->name, result);
        type_require_subtype(s->solver, receiver, field, n->name);
        return result;
    }
    case METHOD: case CALL: {
        Function *named = plain_call(scope->function, scope->locals, n);
        if (!named && (n->kind == METHOD ||
            (n->a->kind == IDENT && parameter_index(scope->function, n->a->token) < 0 &&
             !local_binding(scope->locals, n->a->token))))
            unsupported(n->token, "this named application in principal inference");
        unsigned callee = named ? named_type(s, scope, named, n->token, depth) :
                                  expression_type(s, scope, n->a, depth + 1);
        unsigned result = type_variable(s->solver, n->token);
        TypeTermId args[TYPE_SOLVER_ARGUMENTS];
        unsigned count = 0;
        for (Node *arg = n->b; arg; arg = arg->next) {
            if (arg->name || arg->mode || arg->a->kind == SPREAD || count == TYPE_SOLVER_ARGUMENTS)
                unsupported(arg->token, "these arguments in principal inference");
            args[count++] = expression_type(s, scope, arg->a, depth + 1);
        }
        TypeTermId callable = type_function(s->solver, args, count, result, n->token);
        type_require_subtype(s->solver, callee, callable, n->token);
        return result;
    }
    case CONDITIONAL: {
        unsigned condition = expression_type(s, scope, n->b, depth + 1);
        type_require_subtype(s->solver, condition, type_boolean(), n->b->token);
        unsigned yes = expression_type(s, scope, n->a, depth + 1);
        unsigned no = expression_type(s, scope, n->c, depth + 1);
        if (yes == no) return yes;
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
    case ATOM_SHAPE: printf("%s", type_string(t->atom)); break;
    case FUNCTION_SHAPE:
        printf("(");
        for (unsigned i = 0; i < t->count; ++i) {
            if (i) printf(", ");
            print_shape(s, t->args[i]);
        }
        printf(") -> ");
        print_shape(s, t->result);
        break;
    case RECORD_SHAPE:
        printf("{");
        for (unsigned j = 0; j < t->count; ++j) {
            if (j) printf(", ");
            const TypeTerm *field = type_term(s->solver, t->args[j]);
            printf("%s: ", field->field->text);
            print_shape(s, field->result);
        }
        printf("}");
        break;
    case FIELD_SHAPE:
        printf("{%s: ", t->field->text);
        print_shape(s, t->result);
        printf("}");
        break;
    }
}

typedef struct {
    TypeTermId result;
    bool returned, complete;
} PrincipalFlow;

static void add_result(Inference *s, PrincipalFlow *flow, TypeTermId t, Token *site) {
    if (!flow->returned) {
        flow->result = t;
        flow->returned = true;
    } else if (flow->result != t) {
        TypeTermId join = type_variable(s->solver, site);
        type_require_subtype(s->solver, flow->result, join, site);
        type_require_subtype(s->solver, t, join, site);
        flow->result = join;
    }
}

static PrincipalFlow infer_flow(Inference *s, PrincipalScope scope, Node *body, unsigned depth) {
    if (depth >= PRINCIPAL_DEPTH) error(scope.function->name, "principal inference nesting limit reached");
    Binding locals[PRINCIPAL_LOCALS];
    unsigned count = 0;
    PrincipalFlow flow = {0};
    for (Node *n = body; n; n = n->next) {
        if (flow.complete) unsupported(n->token, "statements after a return in principal inference");
        if (plain_let(n)) {
            Token *name = n->a->token;
            if (count == PRINCIPAL_LOCALS || parameter_index(scope.function, name) >= 0 ||
                local_binding(scope.locals, name))
                unsupported(name, "this local binding in principal inference");
            unsigned type = expression_type(s, &scope, n->b, depth + 1);
            locals[count] = (Binding){name, type, scope.locals};
            scope.locals = &locals[count++];
        } else if (n->kind == RETURN && n->a) {
            add_result(s, &flow, expression_type(s, &scope, n->a, depth + 1), n->token);
            flow.complete = true;
        } else if (n->kind == IF && !n->mode && n->b->kind == BLOCK && !n->b->mode &&
                   (!n->c || (n->c->kind == BLOCK && !n->c->mode))) {
            TypeTermId condition = expression_type(s, &scope, n->a, depth + 1);
            type_require_subtype(s->solver, condition, type_boolean(), n->a->token);
            PrincipalFlow yes = infer_flow(s, scope, n->b->a, depth + 1);
            PrincipalFlow no = n->c ? infer_flow(s, scope, n->c->a, depth + 1) : (PrincipalFlow){0};
            if (yes.returned) add_result(s, &flow, yes.result, n->b->token);
            if (no.returned) add_result(s, &flow, no.result, n->c->token);
            flow.complete = yes.complete && no.complete;
        } else {
            unsupported(n->token, "this body in principal inference");
        }
    }
    return flow;
}

static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent, unsigned depth) {
    if (depth == PRINCIPAL_DEPTH) error(f->name, "principal inference nesting limit reached");
    Node *body = function_body(s->program, f)->a;
    if (!body ||
        f->scheme || f->result || f->outcomes || f->contracts || f->targets ||
        f->heap || f->stack || f->recursion || f->count > TYPE_SOLVER_ARGUMENTS)
        unsupported(f->name, "this declaration in principal inference");
    TypeTermId cycle = 0;
    PrincipalScope scope = {.function = f, .parent = parent, .cycle = &cycle};
    for (int j = 0; j < f->count; ++j) {
        Param *a = &f->params[j];
        if (a->type || a->value || a->copy || a->reference || a->rest || a->atomic)
            unsupported(a->name, "this parameter in principal inference");
        scope.parameters[j] = type_variable(s->solver, a->name);
    }
    PrincipalFlow flow = infer_flow(s, scope, body, depth);
    if (!flow.complete) unsupported(f->name, "a missing return path in principal inference");
    if (cycle) {
        type_require_subtype(s->solver, flow.result, type_term(s->solver, cycle)->result, f->name);
        return cycle;
    }
    return type_function(s->solver, scope.parameters, (unsigned)f->count, flow.result, f->name);
}

Function *principal_select(Program *p, const char *name) {
    Function *f = find_function(p, name, NULL);
    if (!f) fatal("no function '%s' for principal inference", name);
    return f;
}

static TypeTermId concrete_shape(TypeSolver *s, Type type, Module *scope, Token *site, unsigned depth) {
    if (depth == PRINCIPAL_DEPTH) error(site, "principal inference concrete type nesting limit reached");
    if (type == BOOL || (type >= I8 && type <= F64)) return type_atom(s, type, site);
    Record *r = record(type);
    if (!r || r->type != type || r->module != scope || r->count > TYPE_SOLVER_ARGUMENTS || r->tuple ||
        r->properties || r->inherited || r->base || r->dynamic || r->application ||
        r->pool || r->links || r->tag_type || r->callable || r->constrained || r->destroyers)
        unsupported(site, "this concrete argument type in principal inference");
    TypeTermId fields[TYPE_SOLVER_ARGUMENTS];
    unsigned count = 0;
    for (int j = 0; j < r->count; ++j) {
        const Field *field = &r->fields[j];
        if (private_name(field->name) && field->scope != scope) continue;
        if (field->shape || field->merged) unsupported(site, "this concrete record field in principal inference");
        TypeTermId value = concrete_shape(s, field->type, scope, site, depth + 1);
        fields[count++] = type_field(s, field->name, value);
    }
    return type_record(s, fields, count, site);
}

static void solve_inference(Inference *s, const TypeTerm *type, Token *site) {
    type_solve(s->solver);
    if (s->cyclic && !type_result_seeded(s->solver, type->result, type->args, type->count))
        error(site, "recursive principal inference needs a result grounded in a parameter or concrete type");
}

static Type call_shape(Program *p, Function *f, const Type *args, TypeSolver *solver) {
    Inference s = {.solver = solver, .program = p};
    TypeTerm scheme = *type_term(s.solver, infer_function(&s, f, NULL, 0));
    for (unsigned j = 0; j < scheme.count; ++j) {
        Token *site = f->params[j].name;
        TypeTermId actual = concrete_shape(s.solver, args[j], f->module, site, 0);
        type_require_subtype(s.solver, actual, scheme.args[j], site);
    }
    solve_inference(&s, &scheme, f->name);
    return type_single_atom(s.solver, scheme.result);
}

void principal_check_call(Program *p, Function *f, const Type *args) {
    (void)call_shape(p, f, args, type_solver());
}

/*
 * An active specialization contributes bottom until a finite, nonrecursive
 * return supplies a lower bound. Unknown is different: it invalidates the proof.
 */
static const TypeAtomSet exact_bottom = UINT32_C(1) << 31;

typedef struct {
    unsigned remaining;
    bool recursive;
} ExactBudget;

typedef struct ExactScope {
    Function *function;
    const Type *args;
    const struct ExactScope *parent;
    const Binding *locals;
} ExactScope;

static Record *exact_record(Module *module, Type type) {
    Record *r = record(type);
    if (!r || r->type != type || r->module != module || r->count > TYPE_SOLVER_ARGUMENTS ||
        r->tuple || r->properties || r->inherited || r->base || r->dynamic || r->application ||
        r->pool || r->links || r->tag_type || r->callable || r->constrained || r->destroyers ||
        r->capability || r->view || r->view_of || r->borrow_count) return NULL;
    return r;
}

static Type exact_leaf(const ExactScope *scope, Node *n, ExactBudget *budget) {
    if (!budget->remaining) return UNKNOWN;
    --budget->remaining;
    if (n->kind == LITERAL && (is(n->token, "true") || is(n->token, "false"))) return BOOL;
    if (n->kind == IDENT) {
        const Binding *local = local_binding(scope->locals, n->token);
        if (local) return local->type;
        int at = parameter_index(scope->function, n->token);
        return at < 0 ? UNKNOWN : scope->args[at];
    }
    if (n->kind == FIELD) {
        Module *module = scope->function->module;
        Record *r = exact_record(module, exact_leaf(scope, n->a, budget));
        if (!r) return UNKNOWN;
        for (int j = 0; j < r->count; ++j) {
            const Field *field = &r->fields[j];
            if (!field->name || !is(n->name, field->name->text)) continue;
            if (field->shape || field->merged || (private_name(field->name) && field->scope != module))
                return UNKNOWN;
            return field->type;
        }
    }
    return UNKNOWN;
}

static Node *exact_body(Function *f, Node *body, const Type *args) {
    if (!f->module || f->receiver || f->implicit || f->test || f->lemma ||
        f->scheme || f->constraint || f->result || f->outcomes || f->contracts ||
        f->targets || f->heap || f->stack || f->recursion || f->owner ||
        f->count > TYPE_SOLVER_ARGUMENTS || !body || !body->a)
        return NULL;
    for (int j = 0; j < f->count; ++j) {
        const Param *param = &f->params[j];
        if ((!type_atom_set(args[j]) && !exact_record(f->module, args[j])) ||
            param->type || param->value || param->copy || param->reference || param->rest || param->atomic)
            return NULL;
    }
    return body->a;
}

static TypeAtomSet exact_alternatives(Program *p, const ExactScope *scope, Node *n, ExactBudget *budget);

static Type exact_expression(Program *p, const ExactScope *scope, Node *n, ExactBudget *budget) {
    if (n->kind == CONDITIONAL || n->kind == CALL || n->kind == METHOD) {
        TypeAtomSet bounds = exact_alternatives(p, scope, n, budget);
        // An unresolved recursive result cannot select an argument or a local type.
        return bounds & exact_bottom ? UNKNOWN : type_atom_singleton(bounds);
    }
    return exact_leaf(scope, n, budget);
}

typedef struct {
    TypeAtomSet results;
    bool valid, complete;
} ExactFlow;

static ExactFlow exact_flow(Program *p, ExactScope frame, Node *body, ExactBudget *budget) {
    ExactScope *scope = &frame;
    if (body && body->kind == RETURN && !body->next && body->a) {
        TypeAtomSet result = exact_alternatives(p, scope, body->a, budget);
        return (ExactFlow){result, result != 0, true};
    }
    Binding locals[PRINCIPAL_LOCALS];
    unsigned count = 0;
    ExactFlow flow = {.valid = true};
    for (Node *n = body; n; n = n->next) {
        if (!budget->remaining || flow.complete) return (ExactFlow){0};
        --budget->remaining;
        if (plain_let(n)) {
            Token *name = n->a->token;
            if (count == PRINCIPAL_LOCALS || parameter_index(scope->function, name) >= 0 ||
                local_binding(scope->locals, name)) return (ExactFlow){0};
            Type type = exact_expression(p, scope, n->b, budget);
            if (!type_atom_set(type)) return (ExactFlow){0};
            locals[count] = (Binding){name, type, scope->locals};
            scope->locals = &locals[count++];
        } else if (n->kind == RETURN && n->a) {
            TypeAtomSet result = exact_alternatives(p, scope, n->a, budget);
            if (!result) return (ExactFlow){0};
            flow.results |= result;
            flow.complete = true;
        } else if (n->kind == IF && !n->mode && n->b->kind == BLOCK && !n->b->mode &&
                   (!n->c || (n->c->kind == BLOCK && !n->c->mode))) {
            if (type_atom_singleton(exact_alternatives(p, scope, n->a, budget)) != BOOL)
                return (ExactFlow){0};
            ExactFlow yes = exact_flow(p, frame, n->b->a, budget);
            if (!yes.valid) return (ExactFlow){0};
            ExactFlow no = n->c ? exact_flow(p, frame, n->c->a, budget) : (ExactFlow){.valid = true};
            if (!no.valid) return (ExactFlow){0};
            flow.results |= yes.results | no.results;
            flow.complete = yes.complete && no.complete;
        } else {
            return (ExactFlow){0};
        }
    }
    return flow;
}

static TypeAtomSet exact_statements(Program *p, ExactScope frame, Node *body, ExactBudget *budget) {
    ExactFlow flow = exact_flow(p, frame, body, budget);
    return flow.valid && flow.complete ? flow.results : 0;
}

static TypeAtomSet exact_alternatives(Program *p, const ExactScope *scope, Node *n, ExactBudget *budget) {
    if (!budget->remaining) return 0;
    if (n->kind != CONDITIONAL && n->kind != CALL && n->kind != METHOD)
        return type_atom_set(exact_leaf(scope, n, budget));
    --budget->remaining;
    if (n->kind == CONDITIONAL) {
        if (type_atom_singleton(exact_alternatives(p, scope, n->b, budget)) != BOOL) return 0;
        TypeAtomSet yes = exact_alternatives(p, scope, n->a, budget);
        TypeAtomSet no = exact_alternatives(p, scope, n->c, budget);
        return yes && no ? yes | no : 0;
    }
    Function *callee = plain_call(scope->function, scope->locals, n);
    if (!callee || callee->count > TYPE_SOLVER_ARGUMENTS) return 0;
    Type args[TYPE_SOLVER_ARGUMENTS];
    int count = 0;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (count == callee->count || arg->name || arg->mode || arg->a->kind == SPREAD) return 0;
        Type type = exact_expression(p, scope, arg->a, budget);
        if (!type) return 0;
        args[count++] = type;
    }
    if (count != callee->count) return 0;
    for (const ExactScope *parent = scope; parent; parent = parent->parent) {
        if (parent->function != callee) continue;
        for (int j = 0; j < count; ++j)
            if (parent->args[j] != args[j]) return 0;
        budget->recursive = true;
        return exact_bottom;
    }
    Node *result = exact_body(callee, function_body(p, callee), args);
    if (!result) return 0;
    ExactScope child = {.function = callee, .args = args, .parent = scope};
    return exact_statements(p, child, result, budget);
}

Type principal_default_result(Program *p, Function *f, Node *body, const Type *args, bool *recursive) {
    if (p->legacy_inference || p->contexts || p->library || p->cpu_regions) return UNKNOWN;
    Node *result = exact_body(f, body, args);
    if (!result) return UNKNOWN;
    ExactBudget budget = {.remaining = 32};
    ExactScope scope = {.function = f, .args = args};
    Type inferred = type_atom_singleton(exact_statements(p, scope, result, &budget) & ~exact_bottom);
    *recursive = inferred && budget.recursive;
    return inferred;
}

void principal_type(Program *p, const char *name) {
    Function *f = principal_select(p, name);
    Inference inference = {.solver = type_solver(), .program = p};
    Inference *s = &inference;
    const TypeTerm *type = type_term(s->solver, infer_function(s, f, NULL, 0));
    solve_inference(s, type, f->name);
    printf("%s(", f->name->text);
    for (int j = 0; j < f->count; ++j) {
        printf("%s%s: ", j ? ", " : "", f->params[j].name->text);
        print_shape(s, type->args[j]);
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
}
