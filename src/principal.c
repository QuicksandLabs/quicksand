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
} Inference;

typedef struct PrincipalScope {
    Function *function;
    const struct PrincipalScope *parent;
    const Binding *locals;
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

static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent, unsigned depth);

static unsigned expression_type(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (depth == PRINCIPAL_DEPTH) error(n->token, "principal inference nesting limit reached");
    switch (n->kind) {
    case IDENT: {
        const Binding *local = local_binding(scope->locals, n->token);
        if (local) return local->type;
        int at = parameter_index(scope->function, n->token);
        if (at >= 0) return scope->parameters[at];
        Function *f = find_function(s->program, n->token->text, n->token);
        if (!f) error(n->token, "unknown parameter or local-module function in principal inference");
        for (const PrincipalScope *current = scope; current; current = current->parent)
            if (current->function == f) unsupported(n->token, "recursive principal inference");
        return infer_function(s, f, scope, depth + 1);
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
    case CALL: {
        unsigned callee = expression_type(s, scope, n->a, depth + 1);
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

static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent, unsigned depth) {
    if (depth == PRINCIPAL_DEPTH) error(f->name, "principal inference nesting limit reached");
    Node *body = function_body(s->program, f)->a;
    if (!body ||
        f->scheme || f->result || f->outcomes || f->contracts || f->targets ||
        f->heap || f->stack || f->recursion || f->count > TYPE_SOLVER_ARGUMENTS)
        unsupported(f->name, "this declaration in principal inference");
    PrincipalScope scope = {.function = f, .parent = parent};
    for (int j = 0; j < f->count; ++j) {
        Param *a = &f->params[j];
        if (a->type || a->value || a->copy || a->reference || a->rest || a->atomic)
            unsupported(a->name, "this parameter in principal inference");
        scope.parameters[j] = type_variable(s->solver, a->name);
    }
    Binding locals[PRINCIPAL_LOCALS];
    unsigned count = 0;
    for (; body && plain_let(body); body = body->next) {
        Token *name = body->a->token;
        if (count == PRINCIPAL_LOCALS || parameter_index(f, name) >= 0 ||
            local_binding(scope.locals, name))
            unsupported(name, "this local binding in principal inference");
        unsigned type = expression_type(s, &scope, body->b, depth + 1);
        locals[count] = (Binding){name, type, scope.locals};
        scope.locals = &locals[count++];
    }
    if (!body || body->kind != RETURN || body->next || !body->a)
        unsupported(f->name, "this body in principal inference");
    unsigned result = expression_type(s, &scope, body->a, depth + 1);
    return type_function(s->solver, scope.parameters, (unsigned)f->count, result, f->name);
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

static Type call_shape(Program *p, Function *f, const Type *args, TypeSolver *solver) {
    Inference s = {.solver = solver, .program = p};
    const TypeTerm *scheme = type_term(s.solver, infer_function(&s, f, NULL, 0));
    for (unsigned j = 0; j < scheme->count; ++j) {
        Token *site = f->params[j].name;
        TypeTermId actual = concrete_shape(s.solver, args[j], f->module, site, 0);
        type_require_subtype(s.solver, actual, scheme->args[j], site);
    }
    type_solve(s.solver);
    return type_single_atom(s.solver, scheme->result);
}

void principal_check_call(Program *p, Function *f, const Type *args) {
    (void)call_shape(p, f, args, type_solver());
}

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

static Type exact_leaf(const ExactScope *scope, Node *n, unsigned *budget) {
    if (!*budget) return UNKNOWN;
    --*budget;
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

static Node *exact_body(Program *p, Function *f, Node *body, const Type *args) {
    if (f->module != p->root || f->receiver || f->implicit || f->test || f->lemma ||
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

static TypeAtomSet exact_alternatives(Program *p, const ExactScope *scope, Node *n, unsigned *budget);

static Type exact_expression(Program *p, const ExactScope *scope, Node *n, unsigned *budget) {
    if (n->kind == CONDITIONAL || n->kind == CALL)
        return type_atom_singleton(exact_alternatives(p, scope, n, budget));
    return exact_leaf(scope, n, budget);
}

static TypeAtomSet exact_statements(Program *p, ExactScope frame, Node *n, unsigned *budget) {
    ExactScope *scope = &frame;
    if (n->kind == RETURN && !n->next && n->a) return exact_alternatives(p, scope, n->a, budget);
    Binding locals[PRINCIPAL_LOCALS];
    unsigned count = 0;
    for (; n && plain_let(n); n = n->next) {
        Token *name = n->a->token;
        if (!*budget || count == PRINCIPAL_LOCALS || parameter_index(scope->function, name) >= 0 ||
            local_binding(scope->locals, name)) return 0;
        --*budget;
        Type type = exact_expression(p, scope, n->b, budget);
        if (!type_atom_set(type)) return 0;
        locals[count] = (Binding){name, type, scope->locals};
        scope->locals = &locals[count++];
    }
    if (!n || n->kind != RETURN || n->next || !n->a) return 0;
    return exact_alternatives(p, scope, n->a, budget);
}

static TypeAtomSet exact_alternatives(Program *p, const ExactScope *scope, Node *n, unsigned *budget) {
    if (!*budget) return 0;
    if (n->kind != CONDITIONAL && n->kind != CALL) return type_atom_set(exact_leaf(scope, n, budget));
    --*budget;
    if (n->kind == CONDITIONAL) {
        if (type_atom_singleton(exact_alternatives(p, scope, n->b, budget)) != BOOL) return 0;
        TypeAtomSet yes = exact_alternatives(p, scope, n->a, budget);
        TypeAtomSet no = exact_alternatives(p, scope, n->c, budget);
        return yes && no ? yes | no : 0;
    }
    Token *name = n->a->token;
    if (n->a->kind != IDENT || n->a->type || parameter_index(scope->function, name) >= 0 ||
        local_binding(scope->locals, name) ||
        type_name(name->text) || is(name, "disjoint")) return 0;
    Module *module = scope->function->module;
    if (module->type_rules) return 0;
    Function *callee = resolve(module, name);
    int index;
    if (!callee || operator_function(callee) || find_record(module, name) || find_variant(module, name, &index))
        return 0;
    for (const ExactScope *parent = scope; parent; parent = parent->parent)
        if (parent->function == callee) return 0;
    if (callee->count > TYPE_SOLVER_ARGUMENTS) return 0;
    Type args[TYPE_SOLVER_ARGUMENTS];
    int count = 0;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (count == callee->count || arg->name || arg->mode || arg->a->kind == SPREAD) return 0;
        Type type = exact_expression(p, scope, arg->a, budget);
        if (!type) return 0;
        args[count++] = type;
    }
    if (count != callee->count) return 0;
    Node *result = exact_body(p, callee, function_body(p, callee), args);
    if (!result) return 0;
    ExactScope child = {.function = callee, .args = args, .parent = scope};
    return exact_statements(p, child, result, budget);
}

Type principal_default_result(Program *p, Function *f, Node *body, const Type *args) {
    if (p->legacy_inference || p->contexts || p->library || p->cpu_regions) return UNKNOWN;
    Node *result = exact_body(p, f, body, args);
    if (!result) return UNKNOWN;
    unsigned budget = 32;
    ExactScope scope = {.function = f, .args = args};
    return type_atom_singleton(exact_statements(p, scope, result, &budget));
}

void principal_type(Program *p, const char *name) {
    Function *f = principal_select(p, name);
    Inference inference = {.solver = type_solver(), .program = p};
    Inference *s = &inference;
    const TypeTerm *type = type_term(s->solver, infer_function(s, f, NULL, 0));
    type_solve(s->solver);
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
