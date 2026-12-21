#include "principal.h"
#include "incremental.h"

enum {
    PRINCIPAL_TYPES = 256, PRINCIPAL_EDGES = 4096, PRINCIPAL_WORK = 1 << 20,
    PRINCIPAL_DEPTH = 64, PRINCIPAL_ARGS = 8
};

typedef enum { VARIABLE_SHAPE, BOOLEAN_SHAPE, FUNCTION_SHAPE, FIELD_SHAPE } ShapeKind;

typedef struct {
    ShapeKind kind;
    unsigned ordinal, count, result, args[PRINCIPAL_ARGS], incoming, outgoing;
    Token *field;
} Shape;

typedef struct {
    unsigned lower, upper, next_in, next_out;
    Token *site;
} Bound;

typedef struct {
    Shape nodes[PRINCIPAL_TYPES];
    Bound edges[PRINCIPAL_EDGES];
    bool seen[PRINCIPAL_TYPES][PRINCIPAL_TYPES];
    unsigned node_count, edge_count, variables, work;
    Program *program;
} Inference;

typedef struct PrincipalScope {
    Function *function;
    const struct PrincipalScope *parent;
    unsigned parameters[PRINCIPAL_ARGS];
} PrincipalScope;

static unsigned shape(Inference *s, ShapeKind kind, Token *site) {
    if (s->node_count == PRINCIPAL_TYPES) error(site, "principal inference type limit reached");
    unsigned id = s->node_count++;
    s->nodes[id].kind = kind;
    if (kind == VARIABLE_SHAPE) s->nodes[id].ordinal = s->variables++;
    return id;
}

static void require_subtype(Inference *s, unsigned lower, unsigned upper, Token *site) {
    if (++s->work > PRINCIPAL_WORK) error(site, "principal inference work limit reached");
    if (lower == upper || s->seen[lower][upper]) return;
    if (s->edge_count == PRINCIPAL_EDGES) error(site, "principal inference constraint limit reached");
    s->seen[lower][upper] = true;
    Shape *a = &s->nodes[lower], *b = &s->nodes[upper];
    unsigned edge = s->edge_count++;
    s->edges[edge] = (Bound){lower, upper, b->incoming, a->outgoing, site};
    a->outgoing = b->incoming = edge;
}

static void solve(Inference *s) {
    for (unsigned i = 1; i < s->edge_count; ++i) {
        Bound bound = s->edges[i];
        Shape *a = &s->nodes[bound.lower], *b = &s->nodes[bound.upper];
        if (a->kind == VARIABLE_SHAPE) {
            for (unsigned edge = a->incoming; edge; edge = s->edges[edge].next_in)
                require_subtype(s, s->edges[edge].lower, bound.upper, bound.site);
        }
        if (b->kind == VARIABLE_SHAPE) {
            for (unsigned edge = b->outgoing; edge; edge = s->edges[edge].next_out)
                require_subtype(s, bound.lower, s->edges[edge].upper, bound.site);
        }
        if (a->kind == VARIABLE_SHAPE || b->kind == VARIABLE_SHAPE) continue;
        if (a->kind == FUNCTION_SHAPE && b->kind == FUNCTION_SHAPE && a->count == b->count) {
            for (unsigned j = 0; j < a->count; ++j)
                require_subtype(s, b->args[j], a->args[j], bound.site);
            require_subtype(s, a->result, b->result, bound.site);
        } else if (a->kind == FIELD_SHAPE && b->kind == FIELD_SHAPE &&
                   is(a->field, b->field->text)) {
            require_subtype(s, a->result, b->result, bound.site);
        } else if (a->kind != BOOLEAN_SHAPE || b->kind != BOOLEAN_SHAPE) {
            error(bound.site, "incompatible types in principal inference");
        }
    }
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

static unsigned infer_function(Inference *s, Function *f, const PrincipalScope *parent, unsigned depth);

static unsigned expression_type(Inference *s, const PrincipalScope *scope, Node *n, unsigned depth) {
    if (depth == PRINCIPAL_DEPTH) error(n->token, "principal inference nesting limit reached");
    switch (n->kind) {
    case IDENT: {
        Function *owner = scope->function;
        for (int i = 0; i < owner->count; ++i)
            if (is(n->token, owner->params[i].name->text)) return scope->parameters[i];
        Function *f = find_function(s->program, n->token->text, n->token);
        if (!f) error(n->token, "unknown parameter or local-module function in principal inference");
        for (const PrincipalScope *current = scope; current; current = current->parent)
            if (current->function == f) unsupported(n->token, "recursive principal inference");
        return infer_function(s, f, scope, depth + 1);
    }
    case LITERAL:
        if (!is(n->token, "true") && !is(n->token, "false"))
            unsupported(n->token, "this literal in principal inference");
        return 0;
    case FIELD: {
        unsigned receiver = expression_type(s, scope, n->a, depth + 1);
        unsigned result = shape(s, VARIABLE_SHAPE, n->token);
        unsigned field = shape(s, FIELD_SHAPE, n->token);
        s->nodes[field].field = n->name;
        s->nodes[field].result = result;
        require_subtype(s, receiver, field, n->name);
        return result;
    }
    case CALL: {
        unsigned callee = expression_type(s, scope, n->a, depth + 1);
        unsigned result = shape(s, VARIABLE_SHAPE, n->token);
        unsigned callable = shape(s, FUNCTION_SHAPE, n->token);
        Shape *f = &s->nodes[callable];
        f->result = result;
        for (Node *arg = n->b; arg; arg = arg->next) {
            if (arg->name || arg->mode || arg->a->kind == SPREAD || f->count == PRINCIPAL_ARGS)
                unsupported(arg->token, "these arguments in principal inference");
            f->args[f->count++] = expression_type(s, scope, arg->a, depth + 1);
        }
        require_subtype(s, callee, callable, n->token);
        return result;
    }
    case CONDITIONAL: {
        unsigned condition = expression_type(s, scope, n->b, depth + 1);
        require_subtype(s, condition, 0, n->b->token);
        unsigned yes = expression_type(s, scope, n->a, depth + 1);
        unsigned no = expression_type(s, scope, n->c, depth + 1);
        if (yes == no) return yes;
        unsigned result = shape(s, VARIABLE_SHAPE, n->token);
        require_subtype(s, yes, result, n->a->token);
        require_subtype(s, no, result, n->c->token);
        return result;
    }
    default:
        unsupported(n->token, "this expression in principal inference");
    }
}

static void print_shape(const Inference *s, unsigned id) {
    const Shape *t = &s->nodes[id];
    switch (t->kind) {
    case VARIABLE_SHAPE: printf("t%u", t->ordinal); break;
    case BOOLEAN_SHAPE: printf("bool"); break;
    case FUNCTION_SHAPE:
        printf("(");
        for (unsigned i = 0; i < t->count; ++i) {
            if (i) printf(", ");
            print_shape(s, t->args[i]);
        }
        printf(") -> ");
        print_shape(s, t->result);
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
    if (!body || body->kind != RETURN || body->next || !body->a ||
        f->scheme || f->result || f->outcomes || f->contracts || f->targets ||
        f->heap || f->stack || f->recursion || f->count > PRINCIPAL_ARGS)
        unsupported(f->name, "this declaration in principal inference");
    PrincipalScope scope = {.function = f, .parent = parent};
    for (int j = 0; j < f->count; ++j) {
        Param *a = &f->params[j];
        if (a->type || a->value || a->copy || a->reference || a->rest || a->atomic)
            unsupported(a->name, "this parameter in principal inference");
        scope.parameters[j] = shape(s, VARIABLE_SHAPE, a->name);
    }
    unsigned result = expression_type(s, &scope, body->a, depth + 1);
    unsigned id = shape(s, FUNCTION_SHAPE, f->name);
    Shape *type = &s->nodes[id];
    type->result = result;
    type->count = (unsigned)f->count;
    for (int j = 0; j < f->count; ++j) type->args[j] = scope.parameters[j];
    return id;
}

void principal_type(Program *p, const char *name) {
    Function *f = find_function(p, name, NULL);
    if (!f) fatal("no function '%s' for principal inference", name);
    Inference *s = allocate(sizeof(*s));
    s->program = p;
    s->edge_count = 1;
    shape(s, BOOLEAN_SHAPE, f->name);
    Shape *type = &s->nodes[infer_function(s, f, NULL, 0)];
    solve(s);
    printf("%s(", f->name->text);
    for (int j = 0; j < f->count; ++j) {
        printf("%s%s: ", j ? ", " : "", f->params[j].name->text);
        print_shape(s, type->args[j]);
    }
    printf(") -> ");
    print_shape(s, type->result);
    printf("\n");
    for (unsigned i = 1; i < s->edge_count; ++i) {
        Bound edge = s->edges[i];
        if (s->nodes[edge.lower].kind != VARIABLE_SHAPE && s->nodes[edge.upper].kind != VARIABLE_SHAPE)
            continue;
        printf("  ");
        print_shape(s, edge.lower);
        printf(" <: ");
        print_shape(s, edge.upper);
        printf("\n");
    }
}
