#include "compiler.h"
#include "quartz.h"
#include "server.h"
#include "work.h"
#include "incremental.h"
#include "context.h"
#include "context_db.h"
#include "effects.h"
#include "native_target.h"
#include "native_ops.h"
#include "parallel_loop.h"
#include "native_placement.h"
#include "native_pins.h"
#include "generic.h"
#include "members.h"
#include "row_layout.h"
#include "notebook.h"
#include "doc.h"
#include "source_queue.h"
#include "trial.h"
#include "sim_settings.h"
#include "time_units.h"
#include "unit.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Token *at, *end, *result_start;
    int depth, group, arm;
    Function *function;
    Module *module;
    Program *program;
} Parser;

static Node *expression(Parser *p, int minimum);
static Node *block(Parser *p);
static Node *simple(Parser *p);
static void parameters(Parser *p, Function *f);
static Node *proof_method(Parser *p);
static Type parse_type(Parser *p);
static Type parse_view(Parser *p);
static bool begins_view_list(Parser *p);
static Type parse_view_list(Parser *p);
static TypeRule *parameter_rule(Parser *p);
static TypeRule *callable_rule(Parser *p);
static void callable_formals(Scheme *scheme, Function *signature);
static Type function_view(Parser *p);
static bool function_type_ahead(Parser *p, Token *t);
static Token *after_parentheses(Token *open, Token *end);
static void result_type(Parser *p, Function *f);
static unsigned resource_size(Parser *p, Token *kind, bool bytes);

static Node *node(Kind kind, Token *token) {
    Node *n = allocate(sizeof(Node));
    n->kind = kind;
    n->token = token;
    return n;
}

static void enter(Parser *p) {
    if (++p->depth > MAX_DEPTH) error(p->at, "syntax nesting too deep");
}

static Token *ahead(Parser *p, int n) {
    return n <= p->end - p->at ? p->at + n : p->end;
}

static bool take(Parser *p, const char *text) {
    if (!is(p->at, text)) return false;
    ++p->at;
    return true;
}

static void expect(Parser *p, const char *text) {
    if (!take(p, text)) error(p->at, "expected '%s'", text);
}

static bool one_of(Token *t, const char *words) {
    if (t->kind != NAME && t->kind != SYMBOL) return false;
    const char *match = words;
    while ((match = strstr(match, t->text))) {
        if ((match == words || match[-1] == ' ') && (!match[t->length] || match[t->length] == ' ')) return true;
        ++match;
    }
    return false;
}

static Token *name(Parser *p, bool discard) {
    Token *t = p->at;
    if (t->kind != NAME) error(t, "expected an identifier");
    if (one_of(t, "let mut for in while if else return break continue goto become match none err panic true false assert precheck test union class dataclass struct private spawn await atomic"))
        error(t, "'%s' is reserved", t->text);
    if (!(discard && is(t, "_")) && (t->text[t->length - 1] == '_' || strstr(t->text, "___")))
        error(t, "reserved identifier spelling '%s'", t->text);
    ++p->at;
    return t;
}

static bool boundary(Parser *p) {
    return p->at->newline || p->at->kind == END || is(p->at, "}") || is(p->at, ";");
}

static void terminate(Parser *p) {
    if (take(p, ";") || boundary(p)) return;
    error(p->at, "expected a newline or ';' between statements");
}

static Type formal_type(Parser *p, Token *t) {
    Scheme *scheme = p->function ? p->function->scheme : NULL;
    if (!scheme || t->kind != NAME) return UNKNOWN;
    for (unsigned j = 0; j < scheme->count; ++j)
        if (!scheme->formals[j].dimension && is(t, scheme->formals[j].name->text)) return variable_type(j);
    return UNKNOWN;
}

static int size_formal(Parser *p, Token *t) {
    Scheme *scheme = p->function ? p->function->scheme : NULL;
    return dimension_index((TypeBindings){scheme, NULL}, t);
}

static bool type_list_group(Parser *p) {
    if (!is(p->at, "(")) return false;
    int depth = 0;
    for (Token *t = p->at + 1; t < p->end; ++t) {
        if (is(t, "(")) ++depth;
        if (is(t, ")") && --depth < 0) return false;
        if (!depth && is(t, "|")) return true;
    }
    return false;
}

static int compare_types(const void *left, const void *right) {
    Type a = *(const Type *)left, b = *(const Type *)right;
    return (a > b) - (a < b);
}

static void type_choices(Parser *p, TypeRule *rule, bool group) {
    Type local[4];
    Buffer choices = {.data = (unsigned char *)local, .capacity = sizeof(local)};
    Token *start = p->at;
    if (group) expect(p, "(");
    do {
        Token *site = p->at;
        Type type = parse_type(p);
        if (type == VOID || open_type(type)) error(site, "expected a concrete value type");
        append(&choices, &type, sizeof(type));
    } while (take(p, "|"));
    if (group) expect(p, ")");
    if (choices.data == (unsigned char *)local) {
        choices.data = allocate(choices.size);
        memcpy(choices.data, local, choices.size);
    }
    rule->types = (Type *)choices.data;
    rule->count = choices.size / sizeof(Type);
    if (rule->count > 1) {
        qsort(rule->types, rule->count, sizeof(Type), compare_types);
        for (unsigned j = 1; j < rule->count; ++j)
            if (rule->types[j] == rule->types[j - 1]) error(start, "duplicate type in constraint");
    }
    rule->end = p->at;
}

static void refinement_alias(Parser *p, TypeRule *rule) {
    Token *at = p->at;
    if (rule->count != 1) error(at, "a refinement type needs a single base type");
    Type base = rule->types[0];
    if ((!integer(base) && !floating(base) && !string(base)) || (base & (WRAP | TAINT)))
        unsupported(at, format("refinement types over %s", type_string(base)));
    Node *condition = node(CLAUSE, at);
    if (take(p, "where")) condition->a = expression(p, 1);
    Record *r = new_record(rule->module, rule->name);
    r->defined = r->constrained = true;
    r->fields = allocate(sizeof(Field));
    r->count = 1;
    Token *self = allocate(sizeof(Token));
    *self = *at;
    self->kind = NAME;
    self->text = "self";
    self->length = 4;
    r->fields[0] = (Field){.name = self, .type = base};
    r->self = self;
    r->refinement = condition;
    r->distinct = rule->distinct;
    value_slots(r->type);
    rule->types[0] = r->type;
    rule->end = p->at;
}

static TypeFunction *type_function(Module *module, Token *name) {
    for (TypeFunction *f = module->type_functions; f; f = f->next)
        if (is(name, f->name->text)) return f;
    return NULL;
}

static Type function_parameter_type(Parser *p, Token **names, Type *types, unsigned count) {
    for (unsigned j = 0; j < count; ++j) {
        if (is(p->at, names[j]->text) && (is(ahead(p, 1), ",") || is(ahead(p, 1), ")") ||
                                          ahead(p, 1)->kind == NAME)) {
            ++p->at;
            return types[j];
        }
    }
    return parse_type(p);
}

static void type_function_alias(Parser *p, TypeRule *rule, TypeFunction *f) {
    Token *site = p->at++;
    expect(p, "(");
    Parser header = *p;
    header.at = f->params;
    Token *names[MAX_ARGS];
    Type generics[MAX_ARGS];
    unsigned count = 0;
    RefinementScope *scope = allocate(sizeof(RefinementScope));
    scope->names = allocate(MAX_ARGS * sizeof(Token *));
    scope->values = allocate(MAX_ARGS * sizeof(Node *));
    scope->types = allocate(MAX_ARGS * sizeof(Type));
    while (!is(header.at, ")")) {
        if (count + scope->count) {
            expect(&header, ",");
            if (!take(p, ",")) error(p->at, "'%s' needs more arguments", site->text);
        }
        if (count + scope->count == MAX_ARGS) error(header.at, "too many parameters");
        if (take(&header, "generic")) {
            names[count] = name(&header, false);
            generics[count++] = parse_type(p);
            continue;
        }
        Type type = function_parameter_type(&header, names, generics, count);
        if (!integer(type) && !floating(type) && !string(type) && unqualified(type) != BOOL)
            unsupported(header.at, "a comptime type function parameter of this type");
        scope->types[scope->count] = type;
        scope->names[scope->count] = name(&header, false);
        scope->values[scope->count++] = expression(p, 1);
    }
    if (!is(p->at, ")")) error(p->at, "too many arguments for '%s'", site->text);
    ++p->at;
    Parser body = *p;
    body.at = f->body;
    expect(&body, "{");
    expect(&body, "return");
    for (Token *t = body.at + 1; t < f->end && !one_of(t, "where }"); ++t)
        for (unsigned j = 0; j < count; ++j)
            if (is(t, names[j]->text)) unsupported(t, "a comptime type function result built from a generic parameter");
    Type base = function_parameter_type(&body, names, generics, count);
    rule->types = allocate(sizeof(Type));
    rule->types[0] = base;
    rule->count = 1;
    if (is(body.at, "where") || rule->distinct) {
        refinement_alias(&body, rule);
        record(rule->types[0])->refinement_scope = scope;
    } else if (scope->count) {
        error(body.at, "a comptime type function without a where clause cannot use value parameters");
    }
    if (!is(body.at, "}") || body.at + 1 != f->end) error(body.at, "a comptime type function body is one return");
    rule->end = p->at;
}

static void resolve_alias(Parser *p, TypeRule *rule) {
    if (rule->end || rule->kind != TYPE_LIST) return;
    if (rule->resolving) error(rule->name, "cyclic type alias '%s'", rule->name->text);
    rule->resolving = true;
    enter(p);
    Parser alias = *p;
    alias.at = rule->name + 1;
    alias.function = NULL;
    expect(&alias, "=");
    TypeFunction *f = alias.at->kind == NAME && is(ahead(&alias, 1), "(") ? type_function(p->module, alias.at) : NULL;
    if (f) type_function_alias(&alias, rule, f);
    else {
        type_choices(&alias, rule, type_list_group(&alias));
        if (is(alias.at, "where") || rule->distinct) refinement_alias(&alias, rule);
    }
    if (!boundary(&alias)) error(alias.at, "expected a type list or a type alias");
    --p->depth;
    rule->resolving = false;
}

static Type alias_type(Parser *p, Token *t, bool consume) {
    if (!p->module->type_rules) return UNKNOWN;
    TypeRule *rule = consume ? use_type_rule(p->module, t) : find_type_rule(p->module, t);
    if (!rule || rule->kind != TYPE_LIST) return UNKNOWN;
    resolve_alias(p, rule);
    return rule->count == 1 ? rule->types[0] : UNKNOWN;
}

static int table_kind(Token *t) {
    if (is(t, "dict")) return BUILD_DICT;
    if (is(t, "set")) return BUILD_SET;
    if (is(t, "FlatDict")) return BUILD_FLAT_DICT;
    if (is(t, "FlatSet")) return BUILD_FLAT_SET;
    return 0;
}

static bool function_type_ahead(Parser *p, Token *t) {
    if (!is(t, "fn") || t >= p->end || !is(t + 1, "(") || find_record(p->module, t)) return false;
    Token *after = after_parentheses(t + 1, p->end);
    return after && after < p->end && is(after, "->");
}

static bool type_word(Parser *p, Token *t) {
    if (function_type_ahead(p, t)) return true;
    if (is(t, "pool") && t < p->end && is(t + 1, "(") && t + 1 < p->end)
        return (t + 2)->kind == NAME && find_record(p->module, t + 2);
    if (one_of(t, "const restrict") && t < p->end && (t + 1)->kind == NAME) {
        for (Token *next = t + 1; next < p->end && !next->newline; ++next) {
            if (is(next, "*")) return true;
            if (one_of(next, "= ; { }")) return false;
        }
        return false;
    }
    if (table_kind(t)) return t < p->end && is(t + 1, "(") && t + 1 < p->end && !is(t + 2, ")");
    return t->kind == NAME && (type_name(t->text) || formal_type(p, t) || find_record(p->module, t) ||
                                alias_type(p, t, false) ||
                                one_of(t, "list wrap signed unsigned tainted mutable growable Duration Instant"));
}

static bool size_application(Parser *p, Record *model, Token *arg) {
    if (arg->kind != NUMBER && size_formal(p, arg) < 0) return false;
    Scheme *scheme = model_scheme(model);
    return !scheme || !model->defined || model->tag_type || scheme->formals[0].dimension;
}

static bool begins_type(Parser *p) {
    if (!is(p->at, "(")) return type_word(p, p->at);
    Token *t = p->at;
    while (t < p->end && is(t, "(")) ++t;
    if (!type_word(p, t)) return false;
    if (t > p->at + 1 && is(t + 1, ")")) return false;
    if (!table_kind(t) && !one_of(t, "list mutable growable") && one_of(t + 1, "( .") &&
        !quantity_after(t, p->end)) {
        if (!is(t + 1, "(") || t + 1 >= p->end || !p->program->has_models ||
            !generic_record(find_record(p->module, t))) return false;
        Token *arg = t + 2;
        while (arg < p->end && is(arg, "(")) ++arg;
        if (!type_word(p, arg) && !size_application(p, find_record(p->module, t), arg)) return false;
    }
    int depth = 0;
    for (t = p->at + 1; t < p->end; ++t) {
        if (is(t, "(")) ++depth;
        if (is(t, ")") && --depth < 0) return false;
        if (!depth && is(t, ",")) return true;
    }
    return false;
}

static Token *after_parentheses(Token *open, Token *end) {
    if (open >= end || !is(open, "(")) return NULL;
    unsigned depth = 1;
    for (Token *t = open + 1; t < end; ++t) {
        if (is(t, "(")) ++depth;
        if (is(t, ")") && !--depth) return t + 1;
    }
    return NULL;
}

static Token *after_application(Parser *p) {
    if (!p->program->has_models || p->at->kind != NAME || !is(ahead(p, 1), "(") ||
        formal_type(p, p->at) || !generic_record(find_record(p->module, p->at))) return NULL;
    Token *next = after_parentheses(p->at + 1, p->end);
    if (!next) error(p->at, "unclosed generic type arguments");
    return next;
}

static bool type_application(Parser *p) {
    Token *next = after_application(p);
    if (!next || !is(next, ")")) return false;
    Token *saved = p->at;
    p->at += 2;
    bool result = begins_type(p) || size_application(p, find_record(p->module, saved), p->at);
    p->at = saved;
    return result;
}

static bool begins_binding_type(Parser *p) {
    if (function_type_ahead(p, p->at)) return true;
    if (!begins_type(p)) return false;
    if (table_kind(p->at) || one_of(p->at, "( list mutable growable pool") || !one_of(ahead(p, 1), "( .")) return true;
    Token *after = after_application(p);
    if (!after) after = quantity_after(p->at, p->end);
    return after && !after->newline && (one_of(after, "? *") ||
           (after->kind == NAME && !one_of(after, "if else for in not and or")));
}

static Type base_type(Parser *p) {
    Token *t = p->at;
    if (function_type_ahead(p, t))
        unsupported(t, "a function type outside a parameter, result, local binding or list element");
    if (is(t, "pool") && is(ahead(p, 1), "(")) {
        p->at += 2;
        Token *node_type = name(p, false);
        Record *r = find_record(p->module, node_type);
        if (!r) error(node_type, "a typed pool requires a record type");
        if (private_name(r->name) && r->module != p->module) error(node_type, "private node type");
        if (p->program->querying) node_type->record_use = true;
        expect(p, ")");
        return pool_type(p->program, t, r);
    }
    if (take(p, "(")) {
        enter(p);
        Field *fields = allocate(MAX_ARGS * sizeof(Field));
        int count = 0;
        do {
            if (count == MAX_ARGS) error(p->at, "too many tuple fields");
            Type type = function_type_ahead(p, p->at) ? function_view(p) : parse_type(p);
            if (type == VOID) error(t, "void tuple element");
            fields[count].type = type;
            if (p->at->kind == NAME) fields[count].name = name(p, false);
            ++count;
        } while (take(p, ",") && !is(p->at, ")"));
        expect(p, ")");
        --p->depth;
        if (p->result_start == t && fields[0].name) {
            p->function->result_names = allocate((size_t)count * sizeof(Token *));
            for (int j = 0; j < count; ++j) p->function->result_names[j] = fields[j].name;
        }
        return tuple_type(t, fields, count);
    }
    bool tainted = take(p, "tainted");
    if (take(p, "Duration")) return duration_type(p->program, t) | (tainted ? TAINT : 0);
    if (take(p, "Instant")) return instant_type(p->program, t) | (tainted ? TAINT : 0);
    int table = table_kind(p->at);
    if (table) {
        ++p->at;
        expect(p, "(");
        enter(p);
        Type key = parse_type(p);
        Type value = UNKNOWN;
        if (table == BUILD_DICT || table == BUILD_FLAT_DICT) {
            expect(p, ",");
            value = parse_type(p);
        }
        --p->depth;
        expect(p, ")");
        Type type = checked_table(t, key, value, table >= BUILD_FLAT_DICT);
        if (tainted && open_table(type)) unsupported(t, "qualified generic parameter");
        return type | (tainted ? TAINT : 0);
    }
    if (take(p, "list")) {
        expect(p, "(");
        enter(p);
        Type elem = parse_type(p);
        --p->depth;
        if (tainted && open_type(elem)) unsupported(t, "qualified generic parameter");
        expect(p, ")");
        return list_type(t, elem) | (tainted ? TAINT : 0);
    }
    Type variable = formal_type(p, p->at);
    if (variable) {
        if (tainted) unsupported(t, "qualified generic parameter");
        ++p->at;
        return variable;
    }
    Type alias = alias_type(p, p->at, true);
    if (alias) {
        ++p->at;
        return alias | (tainted ? TAINT : 0);
    }
    Record *r = find_record(p->module, p->at);
    if (r) {
        if (p->program->querying) p->at->record_use = true;
        Token *site = p->at++;
        if (generic_record(r)) {
            if (tainted) unsupported(site, "a tainted generic record, qualify its type arguments instead");
            if (!take(p, "(")) error(site, "%s requires type arguments", site->text);
            Type types[MAX_ARGS];
            unsigned count = 0;
            enter(p);
            if (!is(p->at, ")")) {
                do {
                    if (count == MAX_ARGS) error(site, "too many type arguments");
                    int dimension = size_formal(p, p->at);
                    if (dimension >= 0) {
                        types[count++] = variable_type((unsigned)dimension);
                        ++p->at;
                    } else if (p->at->kind == NUMBER) {
                        Token *number = p->at;
                        uint32_t size = resource_size(p, number, false);
                        if (!size || size > MAX_LENGTH) error(number, "a fixed size requires a positive constant integer");
                        types[count++] = SIZE_ARGUMENT | size;
                    } else types[count++] = parse_type(p);
                } while (take(p, ",") && !is(p->at, ")"));
            }
            --p->depth;
            expect(p, ")");
            return apply_type(site, r, types, count);
        }
        return r->type | (tainted ? TAINT : 0);
    }
    bool wrap = take(p, "wrap");
    bool uns = take(p, "unsigned");
    bool sign = !uns && take(p, "signed");
    Type type = p->at->kind == NAME ? type_name(p->at->text) : UNKNOWN;
    if (!type) error(p->at, "expected a type");
    Token *base = p->at++;
    if (is(base, "long")) take(p, "long");
    if (is(base, "long") || is(base, "short")) take(p, "int");
    if (sign || uns) {
        if (!one_of(base, "int short long char")) error(base, "invalid signedness qualifier");
        if (is(base, "char")) type = I8;
        if (uns) ++type;
    }
    if (wrap && !integer(type)) error(t, "wrap requires an integer type");
    if (tainted && type == VOID) error(t, "void cannot be tainted");
    if (is(p->at, "(") && (integer(type) || floating(type))) {
        if (wrap) error(base, "a unit requires checked arithmetic");
        type = quantity_annotation(p->program, p->module, base, type, &p->at, p->end);
    }
    return type | (wrap ? WRAP : 0) | (tainted ? TAINT : 0);
}

static Type parse_type(Parser *p) {
    Token *start = p->at;
    unsigned flags = 0;
    while (one_of(p->at, "const restrict")) {
        unsigned qualifier = is(p->at, "const") ? CONST_POINTER : RESTRICT_POINTER;
        if (flags & qualifier) error(p->at, "duplicate pointer qualifier");
        flags |= qualifier;
        ++p->at;
    }
    Type type = base_type(p);
    if (p->at->newline || !take(p, "*")) {
        if (flags) error(start, "pointer qualifier requires a pointer type");
        return type;
    }
    if (start != p->result_start && !p->at->newline && take(p, "?")) flags |= OPTIONAL_POINTER;
    return checked_pointer(start, type, flags);
}

static Type binding_type(Parser *p, uint8_t *access) {
    bool taint = is(p->at, "tainted") && one_of(ahead(p, 1), "mutable growable");
    if (taint) ++p->at;
    if (!one_of(p->at, "mutable growable")) return parse_type(p);
    Token *qualifier = p->at++;
    expect(p, "(");
    Type type = parse_type(p);
    if (!string(type)) error(qualifier, "%s requires a string type", qualifier->text);
    expect(p, ")");
    *access = is(qualifier, "mutable") ? TEXT_WRITE : TEXT_GROW;
    return type | (taint ? TAINT : 0);
}

static Node *transaction_body(Parser *p, Token *name_token) {
    TransactionBody *body = allocate(sizeof(TransactionBody));
    Function *f = &body->function;
    Token *parameter = name(p, false);
    body->node = (Node){.kind = TRANSACTION_BODY, .token = parameter};
    f->transaction = true;
    f->module = p->module;
    f->start = parameter;
    f->name = name_token;
    f->count = 1;
    f->params = allocate(sizeof(Param));
    f->params->name = parameter;
    expect(p, "=>");
    Parser outer = *p;
    p->function = f;
    p->group = p->arm = 0;
    f->body = block(p);
    f->end = p->at;
    *p = outer;
    p->at = f->end;
    return &body->node;
}

static Node *iteration_names(Parser *p) {
    Node *head = NULL, **tail = &head;
    unsigned count = 1;
    while (take(p, ",")) {
        if (count++ == MAX_ARGS) error(p->at, "too many loop variables");
        *tail = node(IDENT, name(p, true));
        tail = &(*tail)->next;
    }
    return head;
}

static void comprehension_tail(Parser *p, Node *n) {
    n->name = name(p, true);
    n->d = iteration_names(p);
    expect(p, "in");
    n->b = expression(p, 2);
    if (take(p, "if")) n->c = expression(p, 1);
    if (is(p->at, "for")) {
        Node *clause = node(FOR_CLAUSE, p->at++);
        clause->a = n->a;
        n->a = clause;
        comprehension_tail(p, clause);
    }
}

static Node *generator(Parser *p, Token *site, Node *value) {
    Node *n = node(GENERATOR, site);
    n->a = value;
    comprehension_tail(p, n);
    return n;
}

static Node *argument_list(Parser *p, bool reduction, bool braces) {
    const char *close = braces ? "}" : ")";
    expect(p, braces ? "{" : "(");
    ++p->group;
    Node *head = NULL, **tail = &head;
    bool named = false;
    int count = 0;
    while (!take(p, close)) {
        if (++count > MAX_ARGS) error(p->at, "too many arguments");
        Node *arg = node(ARGUMENT, p->at);
        bool spread = take(p, "...");
        if (!spread && p->at->kind == NAME && is(ahead(p, 1), "=")) {
            arg->name = name(p, false);
            ++p->at;
            named = true;
        } else if (!spread && named) {
            error(p->at, "positional argument after named argument");
        }
        if (reduction && !arg->name && !spread && is(p->at, "split") && ahead(p, 1)->kind == NUMBER) {
            ++p->at;
            arg->mode = 1;
        }
        if (spread) {
            arg->a = node(SPREAD, arg->token);
            arg->a->a = expression(p, 1);
        } else if (arg->name && is(arg->name, "body") && p->at->kind == NAME && is(ahead(p, 1), "=>"))
            arg->a = transaction_body(p, arg->name);
        else {
            arg->a = expression(p, 1);
            if (!braces && count == 1 && !arg->name && take(p, "for")) {
                arg->a = generator(p, p->at - 1, arg->a);
                expect(p, close);
                *tail = arg;
                break;
            }
            if (arg->name && is(arg->name, "stack") && arg->a->kind == LITERAL)
                arg->mode = take(p, "KiB") ? 1024 : take(p, "MiB") ? 1048576 : 0;
        }
        *tail = arg;
        tail = &arg->next;
        if (!take(p, ",")) {
            expect(p, close);
            break;
        }
    }
    --p->group;
    return head;
}

/* err("text") and err(f"...") cannot carry a record. */
static bool text_failure(const Node *args) {
    const Node *payload = args ? args->a : NULL;
    return payload && (payload->kind == INTERPOLATE || (payload->kind == LITERAL && payload->token->kind == STRING));
}

static Node *arguments(Parser *p, bool reduction) {
    return argument_list(p, reduction, false);
}

static Node *table(Parser *p, Token *t) {
    Node *n = node(TABLE_LITERAL, t);
    n->mode = BUILD_DICT;
    ++p->group;
    Node **tail = &n->a;
    while (!take(p, "}")) {
        Node *entry = node(ARGUMENT, p->at);
        entry->a = expression(p, 1);
        if (take(p, ":")) entry->b = expression(p, 1);
        int kind = entry->b ? BUILD_DICT : BUILD_SET;
        if (n->a && n->mode != kind) error(entry->token, "cannot mix set and dictionary entries");
        n->mode = kind;
        *tail = entry;
        if (tail == &n->a && take(p, "for")) {
            n->kind = COMPREHENSION;
            comprehension_tail(p, n);
            expect(p, "}");
            break;
        }
        tail = &entry->next;
        if (!take(p, ",")) {
            expect(p, "}");
            break;
        }
    }
    --p->group;
    return n;
}

static Node *table_constructor(Parser *p, Token *t) {
    Node *n = node(TABLE_LITERAL, t);
    n->mode = table_kind(t);
    if (is(ahead(p, 2), ")")) ++p->at;
    else n->type = parse_type(p);
    expect(p, "(");
    if (is(p->at, "seed")) unsupported(p->at, "fixed seeds without input provenance");
    expect(p, ")");
    return n;
}

static Node *array(Parser *p, Token *t) {
    Node *n = node(ARRAY, t);
    ++p->group;
    Node **tail = &n->a;
    while (!take(p, "]")) {
        *tail = expression(p, 1);
        if (tail == &n->a && take(p, "for")) {
            n->kind = COMPREHENSION;
            comprehension_tail(p, n);
            expect(p, "]");
            break;
        }
        tail = &(*tail)->next;
        if (!take(p, ",")) {
            expect(p, "]");
            break;
        }
    }
    --p->group;
    return n;
}

static OutcomeAlternative reason_alternative(Parser *p, unsigned outcome) {
    Token *site = p->at;
    Type payload = built_in_failure(p->module, site, outcome);
    if (payload) {
        ++p->at;
        return payload < 256 ? (OutcomeAlternative){.builtin = (Reason)payload, .family = outcome} :
                               (OutcomeAlternative){.payload = payload, .family = outcome};
    }
    payload = parse_type(p);
    if (payload < 256 || !record(payload) || open_type(payload))
        error(site, "a named outcome alternative requires a concrete record type");
    return (OutcomeAlternative){.payload = payload, .family = outcome};
}

static Node *pattern(Parser *p) {
    enter(p);
    Token *t = p->at;
    Node *n;
    if (t->kind == NUMBER || t->kind == REAL || t->kind == CHARACTER || t->kind == STRING ||
        one_of(t, "true false")) n = node(LITERAL, p->at++);
    else if (take(p, "-")) {
        if (p->at->kind != NUMBER && p->at->kind != REAL) error(p->at, "expected a number");
        n = node(UNARY, t);
        n->mode = NEG;
        n->a = node(LITERAL, p->at++);
    } else {
        n = node(IDENT, name(p, true));
        if (take(p, "(")) {
            n->kind = CALL;
            Node **tail = &n->a;
            if (!take(p, ")")) {
                do {
                    *tail = pattern(p);
                    tail = &(*tail)->next;
                } while (take(p, ",") && !is(p->at, ")"));
                expect(p, ")");
            }
        }
    }
    --p->depth;
    return n;
}

static int8_t preference(Parser *p) {
    bool likely = take(p, "likely");
    if (!likely && !take(p, "unlikely")) return 0;
    if (is(p->at, "(") && is(ahead(p, 1), "-") &&
        (ahead(p, 2)->kind == REAL || ahead(p, 2)->kind == NUMBER) &&
        is(ahead(p, 3), ")"))
        error(p->at + 1, "branch probability must be between 0 and 1");
    if (is(p->at, "(") && is(ahead(p, 2), ")") &&
        (ahead(p, 1)->kind == REAL || ahead(p, 1)->kind == NUMBER)) {
        Token *value = p->at + 1;
        char *digits = allocate(value->length + 1);
        size_t size = 0;
        for (size_t i = 0; i < value->length; ++i)
            if (value->text[i] != '_') digits[size++] = value->text[i];
        char *end;
        errno = 0;
        double probability = strtod(digits, &end);
        if (errno || *end || !(probability >= 0.0 && probability <= 1.0))
            error(value, "branch probability must be between 0 and 1");
        p->at += 3;
        if (probability > 0.5) return (int8_t)(1 + (int)((probability - 0.5) * 200.0 + 0.5));
        if (probability < 0.5) return (int8_t)(-1 - (int)((0.5 - probability) * 200.0 + 0.5));
        return likely ? 1 : -1;
    }
    return likely ? 101 : -101;
}

static Node *match(Parser *p, Token *t, bool statement) {
    Node *m = node(MATCH, t);
    m->mode = statement;
    if (statement && p->at->kind == NAME && is(ahead(p, 1), "=")) {
        m->name = name(p, false);
        ++p->at;
    }
    m->a = expression(p, 1);
    expect(p, "{");
    int outer = p->group;
    p->group = 0;
    Node **tail = &m->b;
    unsigned seen = 0;
    bool closed = false, saw_typed = false;
    while (!take(p, "}")) {
        if (closed) error(p->at, "unreachable arm after '_'");
        int8_t bias = preference(p);
        Node *arm = node(ARM, p->at);
        arm->preference = bias;
        if (!m->type && (one_of(p->at, "ok none err panic") || (is(p->at, "_") && is(ahead(p, 1), "=>")))) {
            if (take(p, "ok")) arm->mode = OK;
            else if (take(p, "none")) arm->mode = NONE;
            else if (take(p, "err")) arm->mode = ERROR;
            else if (take(p, "panic")) arm->mode = PANIC;
            else {
                ++p->at;
                closed = true;
                arm->mode = OTHERWISE;
            }
            if (arm->mode != NONE && !closed) {
                expect(p, "(");
                if (arm->mode && p->at->kind == NAME &&
                    (ahead(p, 1)->kind == NAME || is(ahead(p, 1), "("))) {
                    OutcomeAlternative alternative = reason_alternative(p, arm->mode);
                    arm->type = alternative.payload ? alternative.payload : alternative.builtin;
                }
                if (arm->mode == OK && take(p, "(")) {
                    arm->b = node(TUPLE, p->at);
                    Node **field = &arm->b->a;
                    do {
                        *field = node(ARGUMENT, name(p, true));
                        (*field)->a = node(IDENT, (*field)->token);
                        field = &(*field)->next;
                    } while (take(p, ",") && !is(p->at, ")"));
                    expect(p, ")");
                } else arm->name = name(p, true);
                expect(p, ")");
            }
            if ((arm->type >= 256)) {
                if ((seen & family_mask(arm->mode)) == family_mask(arm->mode))
                    error(arm->token, "duplicate outcome pattern");
                for (Node *prior = m->b; prior; prior = prior->next)
                    if (prior->mode == arm->mode && prior->type == arm->type)
                        error(arm->token, "duplicate outcome pattern");
                saw_typed = true;
            } else {
                unsigned mask = closed ? 1u | ERROR_MASK : arm->type ? 1u << arm->type :
                                arm->mode ? family_mask(arm->mode) : 1u;
                if (!(mask & ~seen)) error(arm->token, "duplicate outcome pattern");
                seen |= mask;
            }
        } else {
            if (seen || saw_typed || m->name) error(p->at, "expected an outcome pattern");
            m->type = 1;
            Node **part = &arm->b;
            do {
                *part = pattern(p);
                part = &(*part)->next;
            } while (take(p, "|"));
            if (take(p, "if")) arm->c = expression(p, 1);
            else if (is(arm->token, "_")) closed = true;
        }
        expect(p, "=>");
        if (!statement) arm->a = expression(p, 1);
        else if (is(p->at, "{")) arm->a = block(p);
        else {
            ++p->arm;
            arm->a = simple(p);
            --p->arm;
        }
        *tail = arm;
        tail = &arm->next;
        if (!take(p, ",")) take(p, ";");
    }
    if (!m->b) error(t, "empty match");
    p->group = outer;
    return m;
}

static Node *interpolation(Parser *p, Token *t) {
    Node *n = node(INTERPOLATE, t);
    Node **tail = &n->a;
    ++p->group;
    while (p->at->kind == PART) {
        *tail = node(LITERAL, p->at++);
        tail = &(*tail)->next;
        *tail = expression(p, 1);
        tail = &(*tail)->next;
        if (p->at->kind != HOLE) error(p->at, "expected end of interpolation");
        ++p->at;
    }
    if (p->at->kind != TAIL) error(p->at, "expected end of interpolated string");
    *tail = node(LITERAL, p->at++);
    --p->group;
    return n;
}

static Node *tuple(Parser *p, Node *first, bool grouped) {
    Node *n = node(TUPLE, first->token);
    Node **tail = &n->a;
    for (int count = 0;; ++count) {
        if (count == MAX_ARGS) error(p->at, "too many tuple fields");
        Node *item = count ? expression(p, 1) : first;
        *tail = node(ARGUMENT, item->token);
        (*tail)->a = item;
        tail = &(*tail)->next;
        if (!take(p, ",") || (grouped && is(p->at, ")"))) break;
    }
    return n;
}

static void prefer_width(Parser *p) {
    expect(p, "(");
    if (p->at->kind != NUMBER || strcmp(p->at->text, "256")) error(p->at, "expected prefer(256)");
    ++p->at;
    expect(p, ")");
}

static Node *cpu_list(Parser *p, bool region) {
    Node *head = NULL, **tail = &head;
    bool prefer = false, fallback = false;
    unsigned prior = 0;
    expect(p, "(");
    do {
        Token *t = p->at;
        if (region && take(p, "prefer")) {
            if (prefer) error(t, "duplicate prefer option");
            prefer = true;
            prefer_width(p);
            continue;
        }
        if (fallback) error(t, "default must be the last CPU variant");
        if (t->kind != NAME) error(t, "expected CPU level or feature");
        ++p->at;
        unsigned profile = profile_name(t);
        unsigned mask = profile_filter(profile);
        if (prior & mask) error(t, "duplicate CPU variant '%s'", t->text);
        if (prior & profile_features(profile)) error(t, "put the most capable CPU variant first");
        prior |= mask;
        fallback = profile == PROFILE_DEFAULT;
        *tail = node(ARGUMENT, t);
        (*tail)->mode = (int)profile;
        tail = &(*tail)->next;
    } while (take(p, ","));
    if (!fallback) error(p->at, "CPU variants require default last");
    expect(p, ")");
    if (region && take(p, "prefer")) {
        if (prefer) error(p->at - 1, "duplicate prefer option");
        prefer = true;
        prefer_width(p);
    }
    if (prefer) head->preference = 1;
    if (p->function) p->function->cpu_regions = true;
    p->program->cpu_regions = true;
    return head;
}

static Node *cpu_dispatch(Parser *p, Token *t, bool sequence) {
    Node *n = node(CPU_DISPATCH, t);
    n->a = cpu_list(p, true);
    if (sequence) n->b = block(p);
    else {
        expect(p, "{");
        n->b = expression(p, 1);
        expect(p, "}");
    }
    return n;
}

static bool named_allocator(Parser *p) {
    if (!is(ahead(p, 1), "(") || ahead(p, 2)->kind != NAME) return false;
    unsigned end = one_of(ahead(p, 3), ". ->") ? 5 : 3;
    return is(ahead(p, end), ")") && ahead(p, end + 1)->kind == NAME && is(ahead(p, end + 2), "{");
}

static bool lambda_header(Parser *p) {
    Token *open = p->at;
    if (!is(open, "(") || open == p->module->tokens.data || !one_of(open - 1, "= ( , [ return move")) return false;
    if (is(open - 1, "move") && (open - 1 == p->module->tokens.data || !one_of(open - 2, "= ( , [ return")))
        return false;
    int depth = 0, braces = 0;
    bool has_default = false;
    Token *close = open;
    for (; close < p->end; ++close) {
        if (one_of(close, "( [")) ++depth;
        else if (one_of(close, ") ]") && !--depth) break;
        if (is(close, "{")) ++braces;
        else if (is(close, "}")) --braces;
        else if (depth == 1 && !braces) {
            if (is(close, "=")) has_default = true;
            else if (is(close, ",")) has_default = false;
        }
    }
    if (p->end - close < 2 || !is(close, ")") || !is(close + 1, "{") || close[1].newline) return false;
    if (close == open + 1) return true;
    Token *last = close - 1;
    if (close == open + 2 && last->kind == NAME && type_name(last->text)) return false;
    return (last->kind == NAME && !type_name(last->text)) || last->kind == NUMBER || last->kind == REAL ||
           last->kind == STRING || last->kind == CHARACTER || (has_default && !braces && one_of(last, ") ] }"));
}

static Node *lambda(Parser *p, bool moves) {
    Token *open = p->at;
    Function *owner = p->function;
    Function *f = allocate(sizeof(Function));
    f->module = p->module;
    f->start = open;
    f->owner = owner;
    f->moves_captures = moves;
    f->name = allocate(sizeof(Token));
    *f->name = *open;
    f->name->kind = NAME;
    f->name->text = "lambda";
    f->name->length = 6;
    p->function = f;
    int group = p->group;
    parameters(p, f);
    if (f->scheme) {
        if (f->scheme->count) unsupported(f->name, "generic parameters on a lambda");
        for (int j = 0; j < f->count; ++j) {
            TypeRule *rule = f->scheme->parameters[j].rule;
            if (rule && rule->kind != CALLABLE)
                unsupported(f->params[j].name, "generic parameters on a lambda");
        }
    }
    p->group = 0;
    f->body = block(p);
    p->group = group;
    f->end = p->at;
    p->function = owner;
    if (owner && !owner->addresses) {
        Token *first = owner->start ? owner->start : p->module->tokens.data;
        for (Token *t = f->body->token; t < f->end && !owner->addresses; ++t) {
            if (!assigned_name(t) && !field_assigned_name(t)) continue;
            for (Token *at = first; at < open && !owner->addresses; ++at)
                if (at->kind == NAME && is(at, t->text)) owner->addresses = true;
        }
    }
    Function **tail = &p->module->lambdas;
    while (*tail) tail = &(*tail)->next;
    *tail = f;
    return node(LAMBDA, open);
}

static Node *primary(Parser *p) {
    Token *t = p->at;
    if (is(t, "move") && is(ahead(p, 1), "(")) {
        ++p->at;
        if (lambda_header(p)) return lambda(p, true);
        --p->at;
    }
    if (lambda_header(p)) return lambda(p, false);
    if (is(t, "new") && ((ahead(p, 1)->kind == NAME && is(ahead(p, 2), "{")) || named_allocator(p))) {
        ++p->at;
        Node *n = node(NEW_NODE, t);
        if (take(p, "(")) {
            n->b = expression(p, 1);
            expect(p, ")");
        }
        n->name = name(p, false);
        if (p->program->querying) n->name->record_use = true;
        if (p->function) p->function->addresses = true;
        n->a = argument_list(p, false, true);
        return n;
    }
    if (take(p, "&") || take(p, "*")) {
        Node *n = node(is(t, "&") ? ADDRESS_OF : DEREFERENCE, t);
        if (p->function && n->kind == ADDRESS_OF) p->function->addresses = true;
        n->a = expression(p, 14);
        if (n->kind == ADDRESS_OF && n->a->kind == IDENT) n->name = n->a->token;
        return n;
    }
    if (take(p, "hoist")) {
        Node *n = node(HOIST, t);
        if (take(p, "(")) {
            ++p->group;
            n->a = expression(p, 1);
            expect(p, ")");
            --p->group;
        } else n->a = expression(p, 1);
        return n;
    }
    if (is(t, "become")) error(t, "become is only valid as a tail statement");
    if (is(t, "perform") && ahead(p, 1)->kind == NAME && is(ahead(p, 2), "(")) {
        ++p->at;
        Node *n = node(PERFORM, p->at);
        n->name = name(p, false);
        n->b = arguments(p, false);
        if (p->function && is(n->name, "Yield") && n->b) p->function->yields = true;
        return n;
    }
    if (take(p, "spawn") || take(p, "await")) {
        Node *n = node(is(t, "spawn") ? SPAWN : AWAIT, t);
        n->a = expression(p, 14);
        return n;
    }
    if (is(t, "isel") && is(ahead(p, 1), "(")) {
        p->at += 2;
        Node *n = node(ISEL, t);
        n->name = name(p, false);
        expect(p, ")");
        if (!form_name(n->name))
            error(n->name, "instruction form '%s' is unavailable, see qs lower --forms", n->name->text);
        n->a = expression(p, is(n->name, "cmov") ? 1 : is(n->name, "bmi2") ? 11 : is(n->name, "lea") ? 12 : 13);
        return n;
    }
    if (take(p, "dispatch")) return cpu_dispatch(p, t, false);
    if (take(p, "comptime")) {
        Node *n = node(COMPTIME, t);
        n->a = expression(p, 1);
        return n;
    }
    if (t->kind == PART || t->kind == TAIL) return interpolation(p, t);
    if (take(p, "destruct")) {
        Node *n = node(DESTRUCT, t);
        n->name = name(p, false);
        return n;
    }
    if (take(p, "sizeof") || take(p, "alignof")) {
        Node *n = node(MEASURE, t);
        if (take(p, "(")) {
            ++p->group;
            if (ahead(p, 1)->kind == NAME && take(p, "dyn")) n->type = parse_view(p);
            else if (begins_view_list(p)) n->type = parse_view_list(p);
            else if (begins_type(p) && (is(p->at, "list") || table_kind(p->at) || !one_of(ahead(p, 1), "( .") ||
                     type_application(p) || quantity_after(p->at, p->end))) n->type = parse_type(p);
            else n->a = expression(p, 1);
            --p->group;
            expect(p, ")");
        } else n->a = expression(p, 14);
        return n;
    }
    if (is(t, "(") && ahead(p, 1)->kind == NAME && is(ahead(p, 2), "=")) {
        Node *n = node(TUPLE, t);
        n->a = arguments(p, false);
        return n;
    }
    if (take(p, "(")) {
        Token *after = quantity_after(p->at, p->end);
        bool measured = after && after + 1 < p->end && is(after, ")") && !after[1].newline &&
                        (after[1].kind == NAME || after[1].kind == NUMBER || after[1].kind == REAL ||
                         one_of(after + 1, "( - +"));
        if (measured || (begins_type(p) && !one_of(ahead(p, 1), "( ."))) {
            Node *n = node(CAST, t);
            n->type = parse_type(p);
            expect(p, ")");
            n->a = expression(p, 14);
            return n;
        }
        ++p->group;
        Node *n = expression(p, 1);
        if (take(p, "for")) n = generator(p, p->at - 1, n);
        else if (is(p->at, ",")) n = tuple(p, n, true);
        expect(p, ")");
        --p->group;
        return n;
    }
    if (take(p, "[")) return array(p, t);
    if (take(p, "match")) return match(p, t, false);
    if (one_of(t, "every some") && ahead(p, 1)->kind == NAME && is(ahead(p, 2), "in")) {
        ++p->at;
        Node *n = node(QUANTIFIER, t);
        n->name = name(p, false);
        expect(p, "in");
        n->b = expression(p, 2);
        expect(p, ":");
        n->a = expression(p, 1);
        return n;
    }
    if (one_of(t, "! ~ - +")) {
        ++p->at;
        Node *n = node(UNARY, t);
        n->mode = is(t, "!") ? NOT : is(t, "~") ? INVERT : is(t, "-") ? NEG : POS;
        n->a = expression(p, 14);
        return n;
    }
    if (one_of(t, "& * ->")) unsupported(t, "pointer expressions");
    if (take(p, "{")) return table(p, t);
    if (table_kind(t) && is(ahead(p, 1), "(")) return table_constructor(p, t);
    if (t->kind == NUMBER || t->kind == REAL || t->kind == CHARACTER ||
        t->kind == STRING || one_of(t, "true false none")) {
        ++p->at;
        Node *literal = node(LITERAL, t);
        if ((t->kind == NUMBER || t->kind == REAL) && t->end == p->at->start && p->at->kind == NAME) {
            literal->name = p->at;
            literal->type = quantity_literal(p->program, p->module, &p->at, p->end);
        }
        return literal;
    }
    if (t->kind == NAME && !one_of(t, "let mut for while if else return break continue assert precheck")) {
        Token *after = after_application(p);
        Token *unit = quantity_after(t, p->end);
        if (!after) after = unit;
        if (one_of(t, "Duration Instant") && is(ahead(p, 1), ".")) unit = after = p->at + 1;
        if (after && (is(after, "(") || (unit && is(after, "."))) && (p->group || !after->newline)) {
            Node *type = node(IDENT, t);
            type->type = parse_type(p);
            return type;
        }
        ++p->at;
        return node(IDENT, t);
    }
    error(t, "expected an expression");
}

static Node *subscript(Parser *p, Node *base, Token *t) {
    Node *n = node(INDEX, t);
    n->a = base;
    ++p->group;
    if (!is(p->at, ":")) n->b = expression(p, 1);
    if (take(p, ":")) {
        n->kind = SLICE;
        if (!is(p->at, "]") && !is(p->at, ":")) n->c = expression(p, 1);
        if (is(p->at, ":")) error(p->at, "slice steps are not supported; use start:end");
    } else {
        Node *last = n->b;
        while (take(p, ",")) {
            last->next = expression(p, 1);
            last = last->next;
        }
    }
    expect(p, "]");
    --p->group;
    return n;
}

static int precedence(Token *t) {
    if (t->kind == NAME) return is(t, "if") ? 1 : one_of(t, "in not") ? 6 : 0;
    if (t->kind != SYMBOL) return 0;
    if (t->length == 1) {
        switch (*t->text) {
        case '*': case '/': case '%': return 13;
        case '+': case '-': return 12;
        case '&': return 10;
        case '^': return 9;
        case '|': return 8;
        case '<': case '>': return 6;
        default: return 0;
        }
    }
    if (one_of(t, "<< >>")) return 11;
    if (is(t, "..")) return 7;
    if (one_of(t, "== != <= >=")) return 6;
    if (is(t, "&&")) return 5;
    if (is(t, "||")) return 4;
    if (is(t, "??")) return 3;
    return 0;
}

static Operator operation(Token *t) {
    static const char *const names[] = {
        "+", "-", "*", "/", [MOD] = "%", "<<", ">>", "&", "|", "^",
        "==", "!=", "<", "<=", ">", ">="
    };
    if (one_of(t, "in not")) return CONTAINS;
    if (is(t, "++")) return ADD;
    if (is(t, "--")) return SUB;
    size_t n = t->length;
    if (n > 1 && !precedence(t)) --n;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        if (names[i] && strlen(names[i]) == n && !memcmp(t->text, names[i], n)) return (Operator)i;
    }
    error(t, "invalid operator");
}

static char *source_span(Token *first, Token *last) {
    while (first < last && is(first, "(") && is(last, ")")) {
        int depth = 0;
        Token *t = first;
        for (; t < last; ++t) {
            if (is(t, "(")) ++depth;
            else if (is(t, ")") && !--depth) break;
        }
        if (t != last) break;
        ++first;
        --last;
    }
    if (first > last || first->source != last->source || last->end - first->start > 60) return NULL;
    return format("%.*s", (int)(last->end - first->start), first->source->bytes + first->start);
}

_Noreturn static void floor_division_hint(Parser *p, Token *begin, Token *op) {
    char *left = source_span(begin, op - 1);
    p->at = op + 1;
    char *right = NULL;
    if (left && p->at->kind != END && !p->at->newline) {
        expression(p, 14);
        right = source_span(op + 1, p->at - 1);
    }
    if (!left || !right) error(op, "use floordiv(a, b) for floor division");
    error(op, "use floordiv(%s, %s) for floor division", left, right);
}

static Node *expression(Parser *p, int minimum) {
    enter(p);
    Token *begin = p->at;
    Node *left = primary(p);
    unsigned length = 0;
    while (p->at->kind != END) {
        Token *t = p->at;
        if (!p->group && t->newline && !is(t, ".")) break;
        if (++length > MAX_DEPTH) error(t, "expression too complex");
        if (is(t, "(")) {
            Node *n = node(CALL, t);
            n->a = left;
            n->b = arguments(p, left->kind == IDENT && is(left->token, "sum"));
            if (left->kind == IDENT && one_of(left->token, "err panic") && !text_failure(n->b))
                p->program->has_typed_failures = true;
            left = n;
        } else if (take(p, ".") || take(p, "->")) {
            Node *n = node(METHOD, t);
            n->a = left;
            n->name = p->at->kind == NUMBER || (one_of(p->at, "union goto") && is(ahead(p, 1), "(")) ?
                      p->at++ : name(p, false);
            if (!is(p->at, "(") || (!p->group && p->at->newline)) n->kind = FIELD;
            else n->b = arguments(p, is(n->name, "sum"));
            if (is(t, "->") && n->kind == FIELD) {
                n->a = node(DEREFERENCE, t);
                n->a->a = left;
            } else if (is(t, "->") && left->kind != IDENT) error(t, "expected an atomic pointer method");
            left = n;
        } else if (take(p, "[")) {
            left = subscript(p, left, t);
        } else {
            if (one_of(t, "div floordiv")) {
                if (minimum > 13) break;
                floor_division_hint(p, begin, t);
            }
            int prec = precedence(t);
            if (prec < minimum) break;
            ++p->at;
            if (prec == 6) {
                Node *n = node(CHAIN, t);
                n->a = left;
                Node **tail = &n->b;
                for (;;) {
                    Node *part = node(BINARY, t);
                    part->mode = operation(t);
                    if (is(t, "not")) expect(p, "in");
                    part->a = expression(p, 7);
                    *tail = part;
                    tail = &part->next;
                    if (precedence(p->at) != 6 || (!p->group && p->at->newline)) break;
                    if (part->mode == CONTAINS || one_of(p->at, "in not"))
                        error(p->at, "membership does not chain");
                    t = p->at++;
                }
                left = n;
            } else if (prec == 1) {
                Node *n = node(CONDITIONAL, t);
                n->a = left;
                n->b = expression(p, 2);
                expect(p, "else");
                n->c = expression(p, 1);
                left = n;
            } else {
                if (prec == 7 && left->kind == RANGE) error(t, "range does not chain");
                Node *n = node(prec == 3 ? COALESCE : prec == 7 ? RANGE : BINARY, t);
                if (prec >= 8) n->mode = operation(t);
                n->a = left;
                if (prec == 3 && one_of(p->at, "return break continue")) n->b = simple(p);
                else n->b = expression(p, prec + (prec != 3));
                left = n;
            }
        }
    }
    --p->depth;
    return left;
}

static Type parse_view(Parser *p) {
    p->program->has_views = true;
    TypeRule *rule = use_type_rule(p->module, p->at);
    Type type;
    if (rule && rule->kind != TYPE_LIST) type = interface_view(rule);
    else {
        Type alias = rule ? alias_type(p, p->at, false) : UNKNOWN;
        Record *r = rule ? record(alias) : find_record(p->module, p->at);
        if (!r || !r->dynamic || (alias & TAINT)) error(p->at, "expected a dyn class or interface");
        if (!rule && p->program->querying) p->at->record_use = true;
        type = view_type(r);
    }
    ++p->at;
    return type;
}

static Type function_view(Parser *p) {
    p->program->has_views = true;
    Token *start = p->at;
    TypeRule *rule = callable_rule(p);
    if (rule->pointers) unsupported(start, "a pointer parameter in a nested or run-time function type");
    return callable_view(p->program, rule);
}

static bool begins_view_list(Parser *p) {
    return is(p->at, "list") && is(ahead(p, 1), "(") &&
           (is(ahead(p, 2), "dyn") || function_type_ahead(p, ahead(p, 2)));
}

static Type parse_view_list(Parser *p) {
    p->at += 2;
    Type type = take(p, "dyn") ? parse_view(p) : function_view(p);
    expect(p, ")");
    return LIST | type;
}

static Token *binding_qualifier(Parser *p) {
    Token *next = ahead(p, 1);
    if (next->kind != NAME || next->newline || (!is(p->at, "scalar") && !register_token(p->at)) ||
        type_word(p, p->at)) return NULL;
    return p->at++;
}

static bool layout_prefix(Parser *p, bool record) {
    if (!one_of(p->at, "aos soa aosoa")) return false;
    Token *after = ahead(p, is(p->at, "aosoa") ? 4 : 1);
    if (after->kind != NAME || after->newline) return false;
    return record == one_of(after, "class dataclass struct dyn");
}

static uint8_t take_layout(Parser *p) {
    if (take(p, "aos")) return ROW_AOS;
    if (take(p, "soa")) return ROW_SOA;
    Token *site = p->at;
    expect(p, "aosoa");
    expect(p, "(");
    uint8_t policy;
    if (take(p, "simd")) policy = ROW_SIMD;
    else if (take(p, "line")) policy = ROW_LINE;
    else {
        unsigned block = resource_size(p, site, false);
        if (!block || (block & (block - 1)) || block > MAX_HEAP)
            error(site, "aosoa requires a power of two within the heap limit");
        policy = (uint8_t)(ROW_BLOCK + __builtin_ctz(block));
    }
    expect(p, ")");
    return policy;
}

static Node *fixed_bound(Parser *p) {
    if (!take(p, "[")) return NULL;
    ++p->group;
    Node *bound = expression(p, 1);
    expect(p, "]");
    --p->group;
    return bound;
}

static Node *jump_statement(Parser *p, Token *t) {
    Node *n = node(GOTO, t);
    if (p->at->newline) error(t, "goto requires a label or a label table");
    if (!take(p, "[")) {
        n->b = node(IDENT, name(p, false));
        return n;
    }
    ++p->group;
    if (is(p->at, "]")) error(t, "goto requires a nonempty label table");
    Node **tail = &n->b;
    do {
        *tail = node(IDENT, name(p, false));
        tail = &(*tail)->next;
    } while (take(p, ",") && !is(p->at, "]"));
    expect(p, "]");
    expect(p, "[");
    n->a = expression(p, 1);
    expect(p, "]");
    --p->group;
    return n;
}

static TrialSettings *trial_settings(Parser *p, Token *token) {
    if (!p->function || (!p->function->test && !trial_generator(p->function)))
        error(token, "'%s' requires a test or property generator", token->text);
    if (!p->function->trial) p->function->trial = allocate(sizeof(TrialSettings));
    return p->function->trial;
}

static Node *test_statement(Parser *p) {
    Token *t = p->at, *next = ahead(p, 1);
    if (next->newline) return NULL;
    if (is(t, "property") && (next->kind == NAME || (is(next, "(") && t->end < next->start))) {
        ++p->at;
        trial_settings(p, t)->draws = true;
        Node *n = node(PROPERTY, t);
        if (begins_binding_type(p)) n->type = parse_type(p);
        n->name = name(p, false);
        if (!p->at->newline && take(p, "=")) n->a = expression(p, 1);
        if (!p->at->newline && take(p, "where")) n->b = expression(p, 1);
        return n;
    }
    if (is(t, "pin") && next->kind == NAME && is(ahead(p, 2), "=")) {
        ++p->at;
        trial_settings(p, t);
        Node *n = node(PIN_CASE, t);
        Node **link = &n->a;
        do {
            Node *part = node(ARGUMENT, p->at);
            part->name = name(p, false);
            expect(p, "=");
            part->a = expression(p, 1);
            *link = part;
            link = &part->next;
        } while (take(p, ","));
        return n;
    }
    if (is(t, "event") && next->kind == STRING) {
        p->at += 2;
        trial_settings(p, t);
        if (!next->length || next->length > 512) error(next, "event label must be 1 to 512 bytes");
        for (size_t j = 0; j < next->length;) {
            const unsigned char *bytes = (const unsigned char *)next->text + j;
            size_t width = scalar_width(bytes, next->length - j);
            if (!width) error(next, "event labels require UTF-8");
            if (*bytes < 32 || *bytes == 127) error(next, "control byte in event label");
            j += width;
        }
        Node *n = node(EVENT, t);
        n->name = next;
        return n;
    }
    if (one_of(t, "assume note") && !one_of(next, "= . ; }") && (!is(next, "(") || t->end < next->start)) {
        ++p->at;
        trial_settings(p, t);
        Node *n = node(is(t, "assume") ? ASSUME : NOTE, t);
        n->a = expression(p, 1);
        return n;
    }
    return NULL;
}

static Type atomic_type(Parser *p) {
    Token *t = p->at++;
    Type type = base_type(p);
    if ((type != BOOL && !integer(type)) || (type & TAINT))
        error(t, "atomic requires an integer or bool");
    return type;
}

static Node *atomic_declaration(Parser *p) {
    Node *n = node(ATOMIC_DECL, p->at);
    n->type = atomic_type(p);
    n->name = name(p, false);
    if (!boundary(p) && take(p, "=")) n->a = expression(p, 1);
    return n;
}

static Node *simple(Parser *p) {
    Token *t = p->at;
    if (one_of(t, "property assume event note pin")) {
        Node *special = test_statement(p);
        if (special) return special;
    }
    if (is(t, "atomic")) return atomic_declaration(p);
    if (take(p, "goto")) return jump_statement(p, t);
    if (take(p, "become")) {
        if (boundary(p)) error(t, "become requires a call in tail position");
        Node *n = node(BECOME, t);
        n->a = expression(p, 1);
        if (n->a->kind != CALL && n->a->kind != METHOD) error(t, "become requires a call in tail position");
        return n;
    }
    if (take(p, "return")) {
        Node *n = node(RETURN, t);
        if (!boundary(p) && !is(p->at, ",") && !is(p->at, ")")) {
            n->a = expression(p, 1);
            if (!p->group && !p->arm && is(p->at, ",")) n->a = tuple(p, n->a, false);
        }
        return n;
    }
    if (take(p, "continue")) return node(CONTINUE, t);
    if (take(p, "break")) return node(BREAK, t);
    if (is(t, "target") && !type_word(p, t)) {
        Token *next = ahead(p, 1);
        if (!next->newline && (next->kind == NAME || next->kind == NUMBER || next->kind == REAL ||
            next->kind == CHARACTER || next->kind == STRING || one_of(next, "- + ! ~") ||
            (is(next, "(") && t->end < next->start))) {
            ++p->at;
            Node *n = node(OBJECTIVE, t);
            n->a = expression(p, 1);
            if (!p->at->newline && take(p, "by")) n->b = expression(p, 1);
            if (!p->at->newline && take(p, "until")) n->c = expression(p, 1);
            return n;
        }
    }
    if (is(t, "assert") || (is(t, "prove") && is(ahead(p, 1), "assert"))) {
        Node *n = node(ASSERT, t);
        n->mode = take(p, "prove");
        expect(p, "assert");
        n->a = expression(p, 1);
        if (!p->at->newline && take(p, "by")) {
            n->mode = true;
            n->b = proof_method(p);
        }
        return n;
    }
    if (take(p, "match")) {
        enter(p);
        Node *n = match(p, t, true);
        --p->depth;
        return n;
    }
    if (is(t, "release") && ahead(p, 1)->kind == NAME && !ahead(p, 1)->newline) {
        ++p->at;
        Node *n = node(RELEASE, t);
        n->name = name(p, false);
        return n;
    }
    uint8_t layout = layout_prefix(p, false) ? take_layout(p) : ROW_DEFAULT;
    Token *qualifier = binding_qualifier(p);
    int mode = take(p, "let") ? 1 : take(p, "mut") ? 2 : take(p, "const") ? 3 : 0;
    if (mode && !qualifier) qualifier = binding_qualifier(p);
    if (mode && !layout && layout_prefix(p, false)) layout = take_layout(p);
    bool split = qualifier && is(qualifier, "scalar");
    if (split && layout) error(qualifier, "scalar requires a record or tuple local");
    if (qualifier && layout) error(qualifier, "cannot pin a collection in a scalar register");
    if (mode == 1 || mode == 2) p->function->explicit_locals = true;
    Type type = UNKNOWN;
    uint8_t access = TEXT_READ;
    if (ahead(p, 1)->kind == NAME && take(p, "dyn")) type = parse_view(p);
    else if (begins_view_list(p)) type = parse_view_list(p);
    else if (function_type_ahead(p, p->at)) type = function_view(p);
    else if (begins_binding_type(p)) {
        type = binding_type(p, &access);
        if (type == VOID) error(t, "variable cannot have type void");
    }
    if (pointer_type(type) && mode == 3) {
        type |= CONST_POINTER;
        mode = 0;
    }
    Node *bound = string(type) ? fixed_bound(p) : NULL;
    Node *lhs;
    if (type || qualifier || (mode && !is(p->at, "("))) lhs = node(IDENT, name(p, true));
    else lhs = expression(p, 1);
    if (type && !bound && is(p->at, "[")) {
        Token *site = p->at;
        bound = fixed_bound(p);
        type = list_type(site, type);
    }
    if (bound && (qualifier || mode == 3 || is(lhs->token, "_") || is(p->at, ",")))
        error(t, "a fixed size requires a single named variable");
    if (!p->group && !p->arm && is(p->at, ",")) lhs = tuple(p, lhs, false);
    Token *op = p->at;
    bool empty = bound && boundary(p);
    if (empty || take(p, "=")) {
        if (lhs->kind != INDEX && lhs->kind != IDENT && lhs->kind != FIELD &&
            lhs->kind != TUPLE && lhs->kind != DEREFERENCE) error(op, "invalid assignment target");
        Node *n = node(ASSIGN, empty ? t : op);
        if (qualifier && (lhs->kind != IDENT || is(lhs->token, "_")))
            error(qualifier, "%s requires one named variable", split ? "scalar" : "register binding");
        n->name = qualifier;
        n->type = type;
        n->text_access = access;
        n->mode = mode;
        n->a = lhs;
        n->bound = bound;
        if (empty) {
            n->b = node(ARRAY, lhs->token);
            n->b->mode = ARRAY_ZERO;
        } else n->b = expression(p, 1);
        if (layout) {
            if (lhs->kind != IDENT || is(lhs->token, "_")) error(t, "layout requires one named declaration");
            n->row_layout = layout;
        }
        if (lhs->kind == TUPLE && !p->group && !p->arm && is(p->at, ",")) n->b = tuple(p, n->b, false);
        return n;
    }
    if (mode || type || qualifier || layout) error(op, "expected '=' and an initializer");
    if (one_of(op, "++ -- += -= *= /= %= <<= >>= &= |= ^=")) {
        ++p->at;
        Node *n = node(UPDATE, op);
        n->mode = operation(op);
        n->a = lhs;
        if (!one_of(op, "++ --")) n->b = expression(p, 1);
        return n;
    }
    Node *n = node(EVAL, t);
    n->a = lhs;
    return n;
}

static Node *clause(Parser *p, bool loop) {
    bool proof = take(p, "prove");
    Node *n = node(CLAUSE, p->at);
    n->mode = proof;
    if (loop) expect(p, "invariant");
    else if (!take(p, "requires")) expect(p, "ensures");
    n->a = expression(p, 1);
    return n;
}

static void loop_body(Parser *p, Node *n) {
    if (take(p, "bound")) {
        expect(p, "(");
        ++p->group;
        n->bound = expression(p, 1);
        --p->group;
        expect(p, ")");
    }
    Node **tail = &n->invariants;
    while (one_of(p->at, "invariant prove")) {
        *tail = clause(p, true);
        tail = &(*tail)->next;
    }
    n->d = block(p);
}

static unsigned resource_size(Parser *p, Token *kind, bool bytes) {
    Token *t = p->at;
    if (t->kind != NUMBER) error(t, "%s needs a nonnegative constant limit", kind->text);
    ++p->at;
    unsigned count = 0;
    for (size_t i = 0; i < t->length; ++i) {
        char c = t->text[i];
        if (c == '_') continue;
        if (c < '0' || c > '9') error(t, "use decimal digits for the %s limit", kind->text);
        unsigned digit = c - '0';
        if (count > (UINT32_MAX - digit) / 10) error(t, "%s limit out of range", kind->text);
        count = count * 10 + digit;
    }
    unsigned scale = 1;
    if (bytes) scale = take(p, "KiB") ? 1024 : take(p, "MiB") ? 1048576 : 1;
    if (count > UINT32_MAX / scale) error(t, "%s limit out of range", kind->text);
    return count * scale;
}

static Scope *settings(Parser *p, Token *t, bool test) {
    Scope *scope = new_scope(p->program, p->module, t);
    scope->test = test;
    if (!test && p->at->kind == NAME) scope->name = name(p, false);
    expect(p, "(");
    Binding **tail = &scope->bindings;
    do {
        Binding *b = allocate(sizeof(Binding));
        Token *first = p->at;
        if (take(p, "*")) {
            b->scope = first;
            expect(p, ".");
            b->slot = name(p, false);
        } else {
            b->slot = name(p, false);
            if (take(p, ".")) {
                b->scope = b->slot;
                b->slot = name(p, false);
                if (take(p, ".")) {
                    b->module = b->scope;
                    b->scope = b->slot;
                    b->slot = name(p, false);
                }
            }
        }
        if (test && b->scope) error(first, "test settings name unqualified slots");
        if (test && sim_setting(p->function, b->slot, &p->at)) continue;
        if (test && one_of(b->slot, "cases size time")) {
            TrialSettings *trial = trial_settings(p, first);
            expect(p, "=");
            unsigned size = resource_size(p, first, false);
            if (is(first, "cases")) {
                if (trial->cases) error(first, "duplicate test cases setting");
                if (!size || size > TRIAL_CASES) error(first, "test cases must be between 1 and %u", TRIAL_CASES);
                trial->cases = size;
            } else if (is(first, "size")) {
                if (trial->has_size) error(first, "duplicate test size setting");
                if (size > TRIAL_SIZE) error(first, "test size exceeds %u", TRIAL_SIZE);
                trial->size = size;
                trial->has_size = true;
            } else {
                if (trial->duration) error(first, "duplicate test time setting");
                uint64_t scale = duration_unit(p->at);
                if (!size || !scale || size > INT64_MAX / scale) error(first, "expected a positive test duration");
                ++p->at;
                trial->duration = size * scale;
            }
            continue;
        }
        if (test && is(b->slot, "dispatch")) {
            if (p->function->all_variants) error(first, "duplicate test dispatch setting");
            expect(p, "=");
            expect(p, "all_variants");
            p->function->all_variants = p->function->cpu_regions = p->program->cpu_regions = true;
            continue;
        }
        b->kind = builtin_slot(b->slot) ? slot_index(b->slot) : HANDLER_SLOT;
        if ((b->kind == BUDGET_SLOT || b->kind == AUTHORITY_SLOT) && (b->scope || test))
            error(first, "a restriction cannot be overridden");
        expect(p, "=");
        if (b->kind == ALLOC_SLOT && is(p->at, "pool") && is(ahead(p, 1), "(")) {
            Token *pool = p->at;
            p->at += 2;
            b->expression = node(IDENT, pool);
            b->region = SCOPE_POOL;
            if (take(p, "capacity")) expect(p, "=");
            b->capacity = resource_size(p, pool, true);
            expect(p, ")");
        } else if (is(p->at, "(") && is(ahead(p, 1), ")") && is(ahead(p, 2), "{")) {
            if (b->kind != RANDOM_SLOT) unsupported(p->at, "lambda for this slot");
            Function *owner = p->function;
            Function *lambda = allocate(sizeof(Function));
            lambda->module = p->module;
            lambda->name = b->slot;
            lambda->start = p->at;
            p->at += 2;
            p->function = lambda;
            lambda->body = block(p);
            lambda->end = p->at;
            p->function = owner;
            b->provider = lambda;
        } else {
            ++p->group;
            b->expression = expression(p, 1);
            --p->group;
        }
        *tail = b;
        tail = &b->next;
    } while (take(p, ",") && !is(p->at, ")"));
    expect(p, ")");
    return scope;
}

static Node *apply_block(Parser *p, Scope *scope) {
    if (!is(p->at, "{")) error(p->at, "apply requires a block inside a function");
    Node *result = node(APPLY, scope->token);
    result->mode = scope->index;
    result->a = block(p);
    return result;
}

static Node *mock(Parser *p, Token *t) {
    Function *owner = p->function;
    if (!owner || !owner->test || p->depth != 1) error(t, "mock belongs at the top level of a test");
    Constraint *options = constraint(p->program, owner);
    if (!options->settings) {
        options->settings = new_scope(p->program, p->module, t);
        options->settings->test = true;
    }
    Function *f = allocate(sizeof(Function));
    f->module = p->module;
    f->start = t;
    f->name = name(p, false);
    for (Mock *m = options->mocks; m; m = m->next)
        if (is(f->name, m->replacement->name->text)) error(f->name, "duplicate mock");
    p->function = f;
    parameters(p, f);
    f->body = block(p);
    f->end = p->at;
    p->function = owner;
    Mock *m = allocate(sizeof(Mock));
    m->replacement = f;
    m->next = options->mocks;
    options->mocks = m;
    return node(BLOCK, t);
}

static unsigned selection_entry(Token *entry, bool prefer) {
    if (prefer) {
        if (is(entry, "lea")) return PREFER_LEA;
        if (is(entry, "shift")) return PREFER_SHIFT;
        if (is(entry, "bmi2")) return PREFER_BMI2;
        if (is(entry, "cmov")) return PREFER_CMOV;
    } else {
        if (is(entry, "div")) return AVOID_DIV;
        if (is(entry, "gather")) return AVOID_GATHER;
        if (is(entry, "microcoded")) return AVOID_MICROCODED;
    }
    error(entry, "unknown isel %s form '%s'", prefer ? "prefer" : "avoid", entry->text);
}

static Node *selection(Parser *p, Token *t) {
    p->at += 2;
    unsigned rules = 0;
    do {
        Token *key = name(p, false);
        if (!one_of(key, "prefer avoid")) error(key, "isel expects prefer or avoid");
        bool prefer = is(key, "prefer");
        if (rules & (prefer ? SELECTION_PREFER : SELECTION_AVOID)) error(key, "duplicate isel %s", key->text);
        expect(p, ":");
        expect(p, "[");
        do {
            Token *entry = name(p, false);
            unsigned bit = selection_entry(entry, prefer);
            if (rules & bit) error(entry, "duplicate isel form '%s'", entry->text);
            if (bit == PREFER_SHIFT && !(rules & PREFER_LEA)) rules |= SHIFT_FIRST;
            rules |= bit;
        } while (take(p, ","));
        expect(p, "]");
    } while (take(p, ","));
    expect(p, "}");
    Node *n = node(SELECTION_BLOCK, t);
    n->mode = (int)rules;
    n->a = block(p);
    return n;
}

static void parallel_options(Parser *p, ParallelLoop *loop) {
    for (;;) {
        Token *option = p->at;
        if (take(p, "first_touch")) {
            if (loop->flags & PAR_FIRST_TOUCH) error(option, "duplicate first_touch");
            loop->flags |= PAR_FIRST_TOUCH;
        } else if (take(p, "reduce")) {
            if (loop->flags & PAR_REDUCE) error(option, "duplicate parallel reduction");
            loop->flags |= PAR_REDUCE;
            expect(p, "(");
            if (!take(p, "+")) unsupported(p->at, "this parallel reduction operator");
            expect(p, ")");
        } else {
            bool deterministic = take(p, "det");
            bool grouped = deterministic || (is(p->at, "(") && is(ahead(p, 1), "grain") &&
                                               is(ahead(p, 2), "=") && is(ahead(p, 4), ")"));
            if (!grouped && !(is(p->at, "grain") && is(ahead(p, 1), "="))) return;
            if (loop->grain || (loop->flags & PAR_ADAPTIVE)) error(option, "duplicate parallel grain");
            if (deterministic) loop->flags |= PAR_DETERMINISTIC;
            if (grouped) expect(p, "(");
            expect(p, "grain");
            expect(p, "=");
            if (take(p, "adaptive")) loop->flags |= PAR_ADAPTIVE;
            else {
                loop->grain = resource_size(p, option, false);
                if (!loop->grain) error(option, "parallel grain must be positive");
            }
            if (grouped) expect(p, ")");
        }
    }
}

static Node *finish_loop(Parser *p, Node *n, ParallelLoop *loop) {
    if (loop) parallel_options(p, loop);
    loop_body(p, n);
    if (!loop) return n;
    if (n->bound || n->invariants) unsupported(n->token, "bounds or invariants on a parallel loop");
    if ((loop->flags & PAR_ADAPTIVE) && (loop->flags & (PAR_DETERMINISTIC | PAR_FIRST_TOUCH | PAR_REDUCE)))
        error(n->token, "adaptive scheduling requires independent iterations without first_touch or reduce");
    if ((loop->flags & PAR_FIRST_TOUCH) && (loop->flags & PAR_REDUCE))
        error(n->token, "first_touch requires a parallel array write");
    loop->node.a = n;
    loop->worker.module = p->module;
    loop->worker.explicit_locals = p->function && p->function->explicit_locals;
    loop->worker.start = loop->node.token;
    loop->worker.end = p->at;
    loop->worker.parallel = loop;
    return &loop->node;
}

static Node *statement(Parser *p) {
    Token *t = p->at;
    if (t->kind == NAME && is(ahead(p, 1), ":") && !ahead(p, 1)->newline) {
        name(p, false);
        expect(p, ":");
        return node(GOTO_LABEL, t);
    }
    int8_t bias = 0;
    if (one_of(t, "likely unlikely") && (is(ahead(p, 1), "if") ||
        (is(ahead(p, 1), "(") && is(ahead(p, 4), "if")))) {
        bias = preference(p);
        if (!is(p->at, "if")) error(t, "branch hint requires an if condition");
        t = p->at;
    }
    unsigned alignment = 0, unroll = 0, peel = 0;
    bool interleave = false;
    Node *guard = NULL;
    while (one_of(t, "align_loop unroll peel interleave unswitch") && is(ahead(p, 1), "(")) {
        p->at += 2;
        if (is(t, "unswitch")) {
            if (guard) error(t, "duplicate unswitch directive");
            guard = node(UNSWITCH, t);
            ++p->group;
            guard->a = expression(p, 1);
            --p->group;
        } else if (one_of(t, "unroll peel interleave")) {
            unsigned *count = is(t, "peel") ? &peel : &unroll;
            if (count == &unroll) {
                bool scheduled = is(t, "interleave");
                if (unroll && interleave != scheduled) error(t, "interleave and unroll cannot be combined");
                interleave = scheduled;
            }
            if (*count) error(t, "duplicate %s directive", t->text);
            *count = resource_size(p, t, false);
            if (!*count || *count > MAX_UNROLL)
                error(t, "%s expects a factor from 1 to %u", t->text, MAX_UNROLL);
        } else {
            if (alignment) error(t, "duplicate align_loop directive");
            alignment = resource_size(p, t, false);
            if (alignment != 16 && alignment != 32 && alignment != 64)
                error(t, "align_loop requires 16, 32 or 64 bytes");
        }
        expect(p, ")");
        if (!one_of(p->at, "for while par align_loop unroll peel interleave unswitch"))
            error(t, "%s requires a loop", t->text);
        t = p->at;
    }
    if (take(p, "dispatch")) return cpu_dispatch(p, t, true);
    if (is(t, "isel") && is(ahead(p, 1), "{")) return selection(p, t);
    if (is(t, "encoding") && is(ahead(p, 1), "(")) {
        p->at += 2;
        Node *n = node(ENCODING_BLOCK, t);
        n->name = name(p, false);
        expect(p, ")");
        if (is(n->name, "vex")) n->mode = ENCODE_VEX;
        else if (is(n->name, "evex")) n->mode = ENCODE_EVEX;
        else if (is(n->name, "short")) n->mode = ENCODE_SHORT;
        else if (is(n->name, "ymm")) n->mode = CAP_YMM;
        else if (is(n->name, "no_vzeroupper"))
            error(n->name, "encoding(no_vzeroupper) requires an unsafe block");
        else error(n->name, "unknown encoding '%s'", n->name->text);
        n->a = block(p);
        return n;
    }
    if (is(t, "thread") && is(ahead(p, 1), ".") && is(ahead(p, 2), "scope") && is(ahead(p, 3), "{")) {
        p->at += 3;
        Node *n = node(THREAD_SCOPE, t);
        n->a = block(p);
        return n;
    }
    if (take(p, "apply")) return apply_block(p, settings(p, t, false));
    if (take(p, "precheck")) {
        Node *n = node(PRECHECK, t);
        expect(p, "(");
        ++p->group;
        if (is(p->at, ")")) error(t, "precheck needs at least one condition");
        Node **tail = &n->a;
        do {
            Node *part = node(CLAUSE, p->at);
            if (p->at->kind == NAME && is(ahead(p, 1), "=")) {
                part->name = name(p, false);
                expect(p, "=");
            }
            part->a = expression(p, 1);
            *tail = part;
            tail = &part->next;
        } while (take(p, ","));
        expect(p, ")");
        --p->group;
        n->b = block(p);
        return n;
    }
    if (take(p, "mock")) return mock(p, t);
    if (is(t, "comptime") && is(ahead(p, 1), "assert")) {
        p->at += 2;
        Node *n = node(ASSERT, t);
        n->mode = 2;
        n->a = expression(p, 1);
        return n;
    }
    bool comptime = is(t, "comptime") && is(ahead(p, 1), "if");
    if (comptime) t = ++p->at;
    if (one_of(t, "unsafe class dataclass union enum comptime proof linear extern yield async transaction"))
        unsupported(t, t->text);
    if (take(p, "if")) {
        enter(p);
        Node *n = node(IF, t);
        n->mode = comptime;
        n->preference = bias ? bias : preference(p);
        if (comptime && n->preference) error(t, "comptime condition cannot have a branch hint");
        n->a = expression(p, 1);
        n->b = block(p);
        if (take(p, "else")) n->c = one_of(p->at, "if likely unlikely comptime") ? statement(p) : block(p);
        --p->depth;
        return n;
    }
    if (take(p, "while")) {
        Node *n = node(WHILE, t);
        n->alignment = (uint8_t)alignment;
        n->unroll = (uint16_t)unroll;
        n->peel = (int)peel;
        n->interleave = interleave;
        n->b = expression(p, 1);
        loop_body(p, n);
        if (guard) {
            guard->b = n;
            return guard;
        }
        return n;
    }
    ParallelLoop *parallel = NULL;
    if (is(t, "par") && is(ahead(p, 1), "for")) {
        if (guard) error(guard->token, "unswitch requires a sequential loop");
        parallel = allocate(sizeof(*parallel));
        parallel->node = (Node){.kind = PARALLEL_LOOP, .token = p->at++};
        parallel->ordinal = ++p->function->parallel_count;
        t = p->at;
    }
    if (take(p, "for")) {
        if (parallel) parallel_options(p, parallel);
        if (!take(p, "(")) {
            Node *n = node(EACH, t);
            n->alignment = (uint8_t)alignment;
            n->unroll = (uint16_t)unroll;
            n->peel = (int)peel;
            n->interleave = interleave;
            n->name = name(p, true);
            n->a = iteration_names(p);
            expect(p, "in");
            n->b = expression(p, 1);
            n = finish_loop(p, n, parallel);
            if (guard) guard->b = n;
            return guard ? guard : n;
        }
        Node *n = node(FOR, t);
        n->alignment = (uint8_t)alignment;
        n->unroll = (uint16_t)unroll;
        n->peel = (int)peel;
        n->interleave = interleave;
        ++p->group;
        if (!is(p->at, ";")) n->a = simple(p);
        expect(p, ";");
        if (!is(p->at, ";")) n->b = expression(p, 1);
        expect(p, ";");
        if (!is(p->at, ")")) n->c = simple(p);
        expect(p, ")");
        --p->group;
        n = finish_loop(p, n, parallel);
        if (guard) guard->b = n;
        return guard ? guard : n;
    }
    if (guard) error(guard->token, "unswitch requires a loop");
    Node *n = simple(p);
    if (n->kind != MATCH) terminate(p);
    return n;
}

static Node *block(Parser *p) {
    enter(p);
    Node *n = node(BLOCK, p->at);
    if (one_of(p->at, "requires ensures bound effects stack recursion")) unsupported(p->at, p->at->text);
    expect(p, "{");
    Node **tail = &n->a;
    while (!take(p, "}")) {
        if (p->at->kind == END) error(n->token, "unclosed block");
        if (take(p, ";")) continue;
        *tail = statement(p);
        if ((*tail)->kind == GOTO_LABEL) ++n->mode;
        tail = &(*tail)->next;
    }
    --p->depth;
    return n;
}

static bool property_prefix(Parser *p) {
    return one_of(p->at, "get set") && ahead(p, 1)->kind == NAME;
}

static bool special_member(Parser *p) {
    return property_prefix(p) || (is(p->at, "operator") && !is(ahead(p, 1), "("));
}

static bool callable_header(Token *name, Token *end) {
    if (name >= end || name->kind != NAME) return false;
    Token *next = after_parentheses(name + 1, end);
    if (!next) return false;
    if (next->newline) {
        while (next < end) {
            if (one_of(next, "effects opt")) {
                next = after_parentheses(next + 1, end);
                if (!next) return false;
            } else if (one_of(next, "pure inline noinline single_thread extern_fp waitfree hot cold")) {
                ++next;
            } else break;
        }
    } else if (one_of(next, "effects pure inline noinline single_thread extern_fp waitfree hot cold opt")) return true;
    if (is(next, "prove")) return next < end && one_of(next + 1, "requires ensures");
    return one_of(next, "{ requires ensures heap recursion stack instances target");
}

static bool code_prefix(Parser *p) {
    if (one_of(p->at, "hot cold")) return ahead(p, 1)->kind == NAME;
    if (!is(p->at, "opt") || !is(ahead(p, 1), "(") || !is(ahead(p, 3), ")")) return false;
    Token *next = ahead(p, 4);
    if (next->kind != NAME) return false;
    if (!next->newline || one_of(next, "effects pure inline noinline single_thread extern_fp waitfree hot cold opt")) return true;
    return ahead(p, 5)->kind == NAME || callable_header(next, p->end);
}

static bool header(Parser *p) {
    if (begins_view_list(p)) return false;
    if (special_member(p)) return true;
    if (is(p->at, "generic") && ahead(p, 1)->kind == NAME) return true;
    if (one_of(p->at, "pure effects inline noinline single_thread extern_fp waitfree") || code_prefix(p)) return true;
    if ((p->at->kind != NAME && !is(p->at, "(")) ||
        one_of(p->at, "if for while match assert precheck return apply dispatch encoding spawn await")) return false;
    Token *saved = p->at;
    if (function_type_ahead(p, p->at)) {
        callable_rule(p);
        bool typed = p->at->kind == NAME && !ahead(p, 1)->newline && is(ahead(p, 1), "(");
        p->at = saved;
        return typed;
    }
    if (begins_binding_type(p)) {
        uint8_t access = TEXT_READ;
        binding_type(p, &access);
        take(p, "?");
        while (one_of(p->at, "err panic")) {
            ++p->at;
            if (take(p, "(")) {
                while (p->at < p->end && !is(p->at, ")")) ++p->at;
                expect(p, ")");
            }
        }
        bool typed = special_member(p) ||
                     (p->at->kind == NAME && !ahead(p, 1)->newline && is(ahead(p, 1), "("));
        p->at = saved;
        return typed;
    }
    return callable_header(p->at, p->end);
}

static uint32_t declared_shape(Parser *p, Function *f) {
    expect(p, "[");
    Token *t = p->at;
    if (t->kind == NUMBER) {
        uint32_t count = resource_size(p, t, false);
        if (!count || count > MAX_LENGTH) error(t, "a fixed size requires a positive constant integer");
        expect(p, "]");
        return count;
    }
    if (f && f->scheme) {
        for (unsigned j = 0; j < f->scheme->count; ++j) {
            Formal *formal = f->scheme->formals + j;
            if (!is(t, formal->name->text)) continue;
            if (formal->bound || formal->by_type)
                error(t, "a generic type cannot also be a size");
            if (formal->anchor < 0) formal->anchor = f->count;
            formal->dimension = f->scheme->dimensions = true;
            ++p->at;
            expect(p, "]");
            return SHAPE_VARIABLE | j;
        }
    }
    error(t, "a fixed size requires a positive constant integer or generic size parameter");
}

static void parameters(Parser *p, Function *f) {
    Param params[MAX_ARGS];
    TypePattern patterns[MAX_ARGS];
    if (instance_method(f)) {
        Token *self = allocate(sizeof(Token));
        *self = *f->name;
        self->kind = NAME;
        self->text = "this";
        self->length = 4;
        bool model = generic_record(f->receiver);
        patterns[f->count] = (TypePattern){.application = model ? receiver_pattern(f->receiver) : UNKNOWN};
        params[f->count++] = (Param){.type = model ? UNKNOWN : f->receiver->type, .name = self};
    }
    bool defaults = false;
    expect(p, "(");
    ++p->group;
    while (!take(p, ")")) {
        if (f->count == MAX_ARGS) error(p->at, "too many parameters");
        if (f->keywords) error(p->at, "keyword rest must be the last parameter");
        Param param = {0};
        param.copy = take(p, "copy");
        TypePattern pattern = {.rule = parameter_rule(p)};
        if (pattern.rule) {
            if (!f->scheme) f->scheme = allocate(sizeof(Scheme));
            if (pattern.rule->open) callable_formals(f->scheme, pattern.rule->members->signature);
        } else if (is(p->at, "atomic")) {
            if (param.copy || f->receiver) error(p->at, "atomic pointers require an ordinary borrowed parameter");
            param.atomic = atomic_type(p);
            expect(p, "*");
            param.type = ATOMIC_REF;
        } else if (begins_view_list(p)) {
            if (param.copy) error(p->at, "a dynamic view list is already borrowed");
            param.type = parse_view_list(p);
        } else if (take(p, "dyn")) {
            if (param.copy) error(p->at, "a dynamic view is already borrowed");
            param.type = parse_view(p);
        } else if (begins_type(p)) param.type = binding_type(p, &param.text_access);
        if (string(param.type) && is(p->at, "[")) {
            if (param.text_access == TEXT_GROW) error(p->at, "a fixed string cannot grow");
            param.shape = declared_shape(p, f);
        }
        if (one_of(p->at, "... ..")) {
            Token *marker = p->at++;
            if (param.copy || param.text_access || pattern.rule || param.shape || param.atomic)
                error(marker, "invalid rest parameter qualifier");
            if (is(marker, "..")) {
                expect(p, "kw");
                if (param.type) error(marker, "keyword rest cannot have a declared type");
                param.rest = KEYWORD_REST;
                f->keywords = (uint8_t)(f->count + 1);
            } else {
                if (f->rest) error(marker, "only one positional rest is allowed");
                param.rest = param.type ? TYPED_REST : POSITIONAL_REST;
                if (param.type) param.type = list_type(marker, param.type);
                f->rest = (uint8_t)(f->count + 1);
                defaults = false;
            }
        }
        if (param.type == VOID) error(p->at, "parameter cannot have type void");
        param.name = name(p, false);
        if (is(p->at, "[")) {
            if (!param.type || param.rest || param.shape || param.text_access || param.atomic)
                error(p->at, "a fixed array parameter requires a single element type");
            param.shape = declared_shape(p, f);
            param.type = list_type(param.name, param.type);
        }
        if ((param.type & TYPE_VARIABLE) && !pointer_type(param.type)) {
            Formal *formal = &f->scheme->formals[variable_index(param.type)];
            if (formal->dimension) error(param.name, "a generic size cannot also be a type");
            formal->by_type = true;
            if (formal->anchor < 0) formal->anchor = f->count;
            else formal->shared = true;
            pattern.variable = param.type;
            param.type = UNKNOWN;
        } else if (open_type(param.type)) {
            anchor_pattern(f->scheme, param.name, param.type, f->count);
            pattern.application = param.type;
            param.type = UNKNOWN;
        }
        for (int i = 0; i < f->count; ++i) {
            if (is(param.name, params[i].name->text)) error(param.name, "duplicate parameter");
        }
        if (take(p, "=")) {
            if (param.atomic) error(param.name, "an atomic pointer cannot have a default");
            if (param.rest) error(param.name, "a rest parameter cannot have a default");
            if (record(list_leaf(param.type)) && record(list_leaf(param.type))->view_of)
                unsupported(param.name, "default dynamic views");
            defaults = true;
            param.value = expression(p, 1);
        } else if (defaults && !param.rest) {
            error(param.name, "required parameter after a default");
        }
        patterns[f->count] = pattern;
        params[f->count++] = param;
        if (!take(p, ",")) {
            expect(p, ")");
            break;
        }
    }
    --p->group;
    size_t bytes = (size_t)f->count * sizeof(Param);
    if (bytes) {
        f->params = allocate(bytes);
        memcpy(f->params, params, bytes);
    }
    if (f->scheme) {
        Scheme *scheme = f->scheme;
        if ((scheme->result & TYPE_VARIABLE) && scheme->formals[variable_index(scheme->result)].dimension)
            error(f->name, "a generic size cannot be used as a result type");
        for (unsigned j = 0; j < scheme->count; ++j)
            if (scheme->formals[j].anchor < 0 && !scheme->formals[j].callable && !is_constructor(f))
                error(scheme->formals[j].name, "generic parameter must occur in the argument types");
        size_t size = (size_t)f->count * sizeof(TypePattern);
        scheme->parameters = allocate(size);
        memcpy(scheme->parameters, patterns, size);
    }
}

static void resource_limit(Parser *p, Function *f) {
    Token *kind = p->at++;
    bool heap = is(kind, "heap"), stack = is(kind, "stack");
    Token **site = heap ? &f->heap : stack ? &f->stack : &f->recursion;
    unsigned *limit = heap ? &f->heap_limit : stack ? &f->stack_limit : &f->depth_limit;
    if (*site) error(kind, "duplicate %s limit", kind->text);
    expect(p, "(");
    *site = p->at;
    *limit = resource_size(p, kind, heap || stack);
    if (heap && take(p, ",")) {
        expect(p, "static");
        f->heap_static = true;
    }
    expect(p, ")");
}

static void effect_bound(Parser *p, Function *f) {
    Constraint *c = constraint(p->program, f);
    if (c->effects) error(p->at, "duplicate effect bound");
    c->effects = p->at;
    if (take(p, "pure")) return;
    expect(p, "effects");
    expect(p, "(");
    if (!take(p, "none")) {
        do {
            Token *family = p->at;
            if (family->kind != NAME || is(family, "none")) error(family, "expected effect name");
            ++p->at;
            Token *member = NULL;
            if (take(p, ".")) {
                member = p->at;
                if (!take(p, "*") && !take(p, "atomic")) name(p, false);
            }
            unsigned mask = effect_mask(family, member);
            if (c->allowed & mask) error(family, "overlapping effect bound");
            c->allowed |= mask;
        } while (take(p, ",") && !is(p->at, ")"));
    }
    expect(p, ")");
}

static void instance_limit(Parser *p, Function *f) {
    Constraint *c = constraint(p->program, f);
    if (c->instances) error(p->at, "duplicate instance limit");
    c->instances = p->at++;
    expect(p, "(");
    Token *t = p->at;
    if (t->kind != NUMBER) error(t, "expected a positive instance limit");
    unsigned n = 0;
    for (size_t j = 0; j < t->length; ++j) {
        unsigned char ch = (unsigned char)t->text[j];
        if (ch == '_') continue;
        if (ch < '0' || ch > '9' || (n = n * 10 + ch - '0') > MAX_INSTANCES)
            error(t, "instance limit must be a decimal integer up to %d", MAX_INSTANCES);
    }
    if (!n) error(t, "expected a positive instance limit");
    c->limit = n;
    ++p->at;
    expect(p, ")");
}

enum { LEMMA_NAME = 3 };

static unsigned category(Function *f) {
    return f->lemma ? LEMMA_NAME : f->example ? 2 : f->test;
}

static Function **position(Module *m, Token *name, Record *receiver, unsigned kind) {
    uint64_t h = UINT64_C(14695981039346656037) ^ (receiver ? receiver->type : 0) ^ kind;
    for (size_t i = 0; i < name->length; ++i)
        h = (h ^ (unsigned char)name->text[i]) * UINT64_C(1099511628211);
    size_t mask = m->name_capacity - 1;
    for (size_t at = (h ^ (h >> 32)) & mask;; at = (at + 1) & mask) {
        Function *f = m->names[at];
        if (!f || (receiver == f->receiver && kind == category(f) && !strcmp(name->text, f->name->text)))
            return &m->names[at];
    }
}

static void index_function(Module *m, Function *f) {
    if (m->name_count * 2 >= m->name_capacity) {
        Function **old = m->names;
        size_t n = m->name_capacity;
        m->name_capacity = n ? n * 2 : 16;
        m->names = allocate(m->name_capacity * sizeof(*m->names));
        for (size_t i = 0; i < n; ++i) {
            Function *entry = old[i];
            if (entry) *position(m, entry->name, entry->receiver, category(entry)) = entry;
        }
    }
    Function **slot = position(m, f->name, f->receiver, category(f));
    if (*slot) {
        if (f->lemma) error(f->name, "duplicate lemma '%s'", f->name->text);
        add_overload(*slot, f);
        return;
    }
    *slot = f;
    ++m->name_count;
}

Function *resolve(Module *m, Token *name) {
    return m->names ? *position(m, name, NULL, false) : NULL;
}

Function *lambda_function(Module *m, Token *open) {
    for (Function *f = m->lambdas; f; f = f->next)
        if (f->start == open) return f;
    fatal("missing lambda declaration");
}

Function *resolve_lemma(Module *m, Token *name) {
    return m->names ? *position(m, name, NULL, LEMMA_NAME) : NULL;
}

Function *public_lemma(Module *m, Token *name) {
    Function *f = resolve_lemma(m, name);
    return f && !private_name(f->name) ? f : NULL;
}

Function *resolve_public(Module *m, Token *name) {
    Function *f = resolve(m, name);
    while (f && operator_function(f) && private_name(f->name)) f = f->member->overload;
    return f && !f->implicit && !private_name(f->name) ? f : NULL;
}

Function *declared_method(Record *receiver, Token *name) {
    receiver = record_model(receiver);
    Module *m = receiver->module;
    Function *f = m && m->names ? *position(m, name, receiver, false) : NULL;
    return f && !is_constructor(f) ? f : NULL;
}

static void result_type(Parser *p, Function *f) {
    if (function_type_ahead(p, p->at)) {
        f->result = function_view(p);
        return;
    }
    p->result_start = p->at;
    f->result = binding_type(p, &f->result_access);
    p->result_start = NULL;
    if (take(p, "?")) f->outcomes = NONE;
    OutcomeAlternative local_alternatives[R_COUNT], *alternatives = local_alternatives;
    size_t count = 0, capacity = R_COUNT;
    while (one_of(p->at, "err panic")) {
        unsigned outcome = is(p->at, "err") ? ERROR : PANIC;
        if (f->outcomes & outcome) error(p->at, "duplicate outcome");
        f->outcomes |= outcome;
        ++p->at;
        if (take(p, "(")) {
            unsigned family_count = 0;
            do {
                Token *t = p->at;
                if (family_count++ == OUTCOME_LIMIT)
                    error(t, "outcome declaration exceeds the 14-bit alternative index");
                OutcomeAlternative alternative = reason_alternative(p, outcome);
                if (alternative.builtin) {
                    if (f->reason_mask & (1u << alternative.builtin)) error(t, "duplicate outcome type");
                    f->reason_mask |= 1u << alternative.builtin;
                } else {
                    uint16_t duplicate;
                    if (outcome_row_tag((OutcomeRow){alternatives, count}, alternative, &duplicate))
                        error(t, "duplicate outcome type");
                    p->program->has_typed_failures = true;
                }
                if (count == capacity) {
                    capacity *= 2;
                    OutcomeAlternative *grown = allocate(capacity * sizeof(*grown));
                    memcpy(grown, alternatives, count * sizeof(*grown));
                    alternatives = grown;
                }
                alternatives[count++] = alternative;
            } while (take(p, "|"));
            expect(p, ")");
        }
    }
    if (count) {
        OutcomeAlternative *items = allocate(count * sizeof(*items));
        memcpy(items, alternatives, count * sizeof(*items));
        f->outcome_row = (OutcomeRow){items, count};
    }
}

static void interface_body(Parser *p, TypeRule *rule) {
    enter(p);
    expect(p, "{");
    Function *owner = p->function;
    Module members = {0};
    TypeMember **tail = &rule->members;
    while (!take(p, "}")) {
        if (take(p, ";")) continue;
        if (is(p->at, "operation")) unsupported(p->at, "protected interface operations");
        bool hidden = take(p, "private");
        Function *f = allocate(sizeof(Function));
        f->module = p->module;
        f->start = p->at;
        p->function = f;
        if (one_of(p->at, "pure effects")) effect_bound(p, f);
        result_type(p, f);
        bool property = property_prefix(p);
        if (property && is(p->at, "set")) unsupported(p->at, "mutable interface receivers");
        if (property) ++p->at;
        f->name = name(p, false);
        f->name->file_local = hidden;
        bool method = is(p->at, "(");
        if (method) {
            parameters(p, f);
            if (property) property_declaration(f, false, hidden);
            if (one_of(p->at, "pure effects")) effect_bound(p, f);
            for (int j = 0; j < f->count; ++j) {
                if (!f->params[j].type) error(f->params[j].name, "interface parameters require concrete types");
            }
        } else {
            if (property) error(f->name, "getter requires a parameter list");
            if (f->result == VOID) error(f->name, "an interface field cannot have type void");
            if (f->outcomes || is(p->at, "=")) unsupported(f->name, "optional interface fields");
            if (f->constraint) error(f->name, "an interface field cannot declare effects");
        }
        index_function(&members, f);
        f->end = p->at;
        if (p->program->documentation)
            doc_declaration(p->program->documentation, f->start, f->end, f->name, rule->name, NULL);
        *tail = allocate(sizeof(TypeMember));
        (*tail)->signature = f;
        (*tail)->method = method;
        tail = &(*tail)->next;
        ++rule->count;
        if (!take(p, ",")) terminate(p);
    }
    rule->end = p->at;
    p->function = owner;
    --p->depth;
}

static TypeRule *inline_rule(Parser *p, bool group) {
    Token *start = p->at;
    TypeRule *rule = allocate(sizeof(TypeRule));
    rule->module = p->module;
    if (is(start, "{")) {
        rule->kind = STRUCTURAL;
        interface_body(p, rule);
    } else type_choices(p, rule, group);
    rule->name = allocate(sizeof(Token));
    *rule->name = *start;
    size_t length = p->at[-1].end - start->start;
    rule->name->text = length < 160 ? slice(start->source->bytes + start->start, length) :
                       rule->kind == TYPE_LIST ? "inline type list" : "inline interface";
    rule->name->length = (uint32_t)strlen(rule->name->text);
    return rule;
}

static void callable_formal(Scheme *scheme, Type type) {
    if ((type & TYPE_VARIABLE) && !pointer_type(type)) scheme->formals[variable_index(type)].callable = true;
}

static void callable_formals(Scheme *scheme, Function *signature) {
    for (int j = 0; j < signature->count; ++j) callable_formal(scheme, signature->params[j].type);
    callable_formal(scheme, signature->result);
}

static TypeRule *callable_rule(Parser *p) {
    Token *start = p->at;
    TypeRule *rule = allocate(sizeof(TypeRule));
    rule->module = p->module;
    rule->kind = CALLABLE;
    Function *owner = p->function;
    Function *f = allocate(sizeof(Function));
    f->module = p->module;
    f->start = start;
    f->name = start;
    p->function = f;
    f->scheme = owner ? owner->scheme : NULL;
    p->at += 2;
    enter(p);
    ++p->group;
    Param params[MAX_ARGS];
    int count = 0;
    while (!take(p, ")")) {
        if (count == MAX_ARGS) error(p->at, "too many parameters");
        Token *site = p->at;
        Type type = function_type_ahead(p, site) ? function_view(p) : parse_type(p);
        if (type == VOID) error(site, "parameter cannot have type void");
        rule->open |= open_type(type);
        rule->pointers |= pointer_type(type);
        params[count++] = (Param){.type = type, .name = site};
        if (!take(p, ",")) {
            expect(p, ")");
            break;
        }
    }
    --p->group;
    --p->depth;
    expect(p, "->");
    result_type(p, f);
    if (pointer_type(f->result)) unsupported(start, "a pointer result in a function type");
    rule->open |= open_type(f->result);
    f->scheme = NULL;
    if (count) {
        f->params = allocate((size_t)count * sizeof(Param));
        memcpy(f->params, params, (size_t)count * sizeof(Param));
    }
    f->count = count;
    f->end = p->at;
    p->function = owner;
    rule->name = allocate(sizeof(Token));
    *rule->name = *start;
    size_t length = p->at[-1].end - start->start;
    rule->name->text = length < 160 ? slice(start->source->bytes + start->start, length) : "function type";
    rule->name->length = (uint32_t)strlen(rule->name->text);
    f->name = rule->name;
    rule->members = allocate(sizeof(TypeMember));
    rule->members->signature = f;
    rule->members->method = true;
    rule->count = 1;
    rule->end = p->at;
    return rule;
}

static TypeRule *parameter_rule(Parser *p) {
    if (function_type_ahead(p, p->at)) return callable_rule(p);
    if (is(p->at, "{")) return inline_rule(p, false);
    if (type_list_group(p)) return inline_rule(p, true);
    if (!p->module->type_rules || formal_type(p, p->at)) return NULL;
    TypeRule *rule = use_type_rule(p->module, p->at);
    if (!rule) return NULL;
    resolve_alias(p, rule);
    if (rule->kind == TYPE_LIST && rule->count == 1) return NULL;
    ++p->at;
    return rule;
}

static void generic_header(Parser *p, Function *f, bool model) {
    Formal formals[MAX_ARGS];
    unsigned count = 0;
    do {
        if (count == MAX_ARGS) error(p->at, "too many generic parameters");
        Token *identifier = name(p, false);
        if (type_name(identifier->text) || one_of(identifier, "list dict set FlatDict FlatSet wrap signed unsigned tainted mutable growable"))
            error(identifier, "generic parameter shadows a primitive type");
        for (unsigned j = 0; j < count; ++j)
            if (is(identifier, formals[j].name->text)) error(identifier, "duplicate generic parameter");
        TypeRule *bound = NULL;
        if (take(p, "=")) {
            if (function_type_ahead(p, p->at)) bound = callable_rule(p);
            else if ((bound = use_type_rule(p->module, p->at))) ++p->at;
            else bound = inline_rule(p, type_list_group(p));
        }
        formals[count++] = (Formal){.name = identifier, .bound = bound, .anchor = -1};
    } while (take(p, ","));
    if (!p->at->newline) error(p->at, "generic parameters belong on the line above the declaration");
    if (!model && one_of(p->at, "class dataclass struct interface union"))
        unsupported(p->at, "this generic type declaration");
    f->scheme = allocate(sizeof(Scheme));
    f->scheme->count = count;
    size_t bytes = count * sizeof(Formal);
    f->scheme->formals = allocate(bytes);
    memcpy(f->scheme->formals, formals, bytes);
}

static void call_style(Parser *p, Function *f) {
    if (take(p, "extern_fp")) {
        if (f->host_fp) error(p->at - 1, "duplicate extern_fp directive");
        expect(p, "(");
        expect(p, "host");
        expect(p, ")");
        f->host_fp = true;
        return;
    }
    if (take(p, "waitfree")) {
        if (f->waitfree) error(p->at - 1, "duplicate waitfree directive");
        f->waitfree = true;
        return;
    }
    if (take(p, "single_thread")) {
        if (f->single_thread) error(p->at - 1, "duplicate single_thread directive");
        f->single_thread = true;
        return;
    }
    if (f->inlining) error(p->at, "conflicting inline directive");
    f->inlining = is(p->at++, "inline") ? INLINE_CALL : NOINLINE_CALL;
}

static void code_style(Parser *p, Function *f) {
    if (take(p, "opt")) {
        if (f->optimize_size) error(p->at - 1, "duplicate opt(size) directive");
        expect(p, "(");
        if (!take(p, "size")) error(p->at, "expected opt(size)");
        expect(p, ")");
        f->optimize_size = true;
    } else {
        if (f->placement) error(p->at, "conflicting hot or cold placement");
        f->placement = is(p->at++, "hot") ? HOT_CODE : COLD_CODE;
        p->program->place_functions = true;
    }
}

static void callable_name(Parser *p, Function *f, bool hidden) {
    bool property = property_prefix(p);
    bool setter = property && is(p->at, "set");
    if (property) {
        if (!f->receiver) error(p->at, "a property requires a record receiver");
        ++p->at;
    }
    if (is(p->at, "operator") && !is(ahead(p, 1), "(")) {
        ++p->at;
        Token *site = p->at;
        unsigned code;
        if (take(p, "[")) {
            if (!property) error(site, "indexing operator requires get or set");
            expect(p, "]");
            code = setter ? ITEM_SET : ITEM_GET;
        } else {
            if (property) error(site, "get and set only apply to indexing operators");
            if (take(p, "~")) code = INVERT;
            else if (take(p, "floordiv")) code = FLOOR_DIV;
            else if (one_of(site, "+ - * / % & | ^ << >> == != < <= > >= in")) {
                code = operation(p->at++);
            } else if (one_of(site, "+= -= *= /= %= &= |= ^= <<= >>=")) {
                code = UPDATE_BASE + operation(p->at++);
            } else error(site, "operator '%s' cannot be overloaded", site->text);
        }
        f->name = site;
        parameters(p, f);
        operator_declaration(f, code, hidden);
        return;
    }
    f->name = f->receiver && is(p->at, "goto") ? p->at++ : name(p, false);
    f->name->file_local = hidden;
    parameters(p, f);
    if (property) property_declaration(f, setter, hidden);
}

static bool example_header(Parser *p) {
    return is(p->at, "example") && ahead(p, 1)->kind == STRING;
}

static bool simulation_header(Parser *p) {
    if (!is(p->at, "sim")) return false;
    Token *next = ahead(p, 1);
    return next->kind == STRING || is(next, "{") || (is(next, "(") && is(ahead(p, 3), "="));
}

static bool constructor_name(Parser *p, Record *receiver) {
    if (!receiver || !is(p->at, receiver->name->text) || !is(ahead(p, 1), "(")) return false;
    if (!generic_record(receiver)) return true;
    Token *next = after_application(p);
    return !next || next->newline || next->kind != NAME ||
           one_of(next, "requires ensures prove heap stack recursion inline noinline pure effects target instances");
}

static Function *function(Parser *p, Record *receiver, bool hidden, Token *subject) {
    Function *f = allocate(sizeof(Function));
    f->start = p->at;
    f->module = p->module;
    f->receiver = receiver;
    Function *owner = p->function;
    p->function = f;
    if (take(p, "property_generator")) {
        if (receiver) error(f->start, "a property generator must be a module declaration");
        f->trial = allocate(sizeof(TrialSettings));
        f->trial->generator = true;
        if (!begins_type(p)) error(p->at, "a property generator requires an explicit result type");
    }
    if (generic_record(receiver)) {
        if (is(p->at, "generic")) unsupported(p->at, "additional method type parameters on a generic record");
        f->scheme = method_scheme(receiver);
    }
    if (take(p, "generic")) generic_header(p, f, false);
    if (example_header(p)) {
        if (!subject) error(p->at, "an example must follow a declaration");
        f->example = subject;
    }
    bool simulation = simulation_header(p);
    if (take(p, simulation ? "sim" : f->example ? "example" : "test")) {
        const char *label = simulation ? "a simulation" : f->example ? "an example" : "a test";
        if (hidden) error(f->start, "%s cannot declare visibility", label);
        if (f->scheme) error(f->start, "%s cannot declare generic parameters", label);
        if (simulation) sim_settings(f)->block = true;
        if (simulation && p->at->kind != STRING) {
            f->name = allocate(sizeof(Token));
            *f->name = *f->start;
            f->name->kind = STRING;
            f->name->text = format("sim@%u:%u", f->start->line, f->start->column);
            f->name->length = (unsigned)strlen(f->name->text);
        } else {
            if (p->at->kind != STRING) error(p->at, "expected a test name in quotes");
            f->name = p->at++;
        }
        if (memchr(f->name->text, 0, f->name->length))
            error(f->name, "NUL in %s name", f->example ? "example" : "test");
        f->test = true;
        if (is(p->at, "(")) constraint(p->program, f)->settings = settings(p, f->name, true);
        sim_configure(p->program, f);
    } else {
        while (one_of(p->at, "private pure effects inline noinline single_thread extern_fp waitfree") || code_prefix(p)) {
            if (take(p, "private")) {
                if (hidden) error(p->at - 1, "duplicate private modifier");
                hidden = true;
            } else if (one_of(p->at, "inline noinline single_thread extern_fp waitfree")) call_style(p, f);
            else if (code_prefix(p)) code_style(p, f);
            else effect_bound(p, f);
        }
        bool constructor = constructor_name(p, receiver);
        if (constructor) {
            f->name = name(p, false);
            f->name->file_local = hidden;
            constructor_declaration(f);
            if (generic_record(receiver))
                for (unsigned j = 0; j < f->scheme->count; ++j) f->scheme->formals[j].anchor = -1;
            parameters(p, f);
        } else if (begins_type(p)) {
            result_type(p, f);
            if (open_type(f->result)) {
                f->scheme->result = f->result;
                f->result = UNKNOWN;
            }
        }
        if (trial_generator(f) && is(p->at, "{")) {
            f->trial->automatic = true;
            f->name = allocate(sizeof(Token));
            *f->name = *f->start;
            f->name->text = format("property_generator %s", type_string(f->result));
            f->name->length = (unsigned)strlen(f->name->text);
            f->name->file_local = hidden;
        } else if (!constructor) callable_name(p, f, hidden);
        if (trial_generator(f) && (f->result == VOID || f->result == NEVER || is(f->name, "main")))
            error(f->name, "a property generator must produce a value and cannot be main");
        Node **tail = &f->contracts;
        while (one_of(p->at, "heap stack recursion requires ensures prove pure effects instances target") ||
               one_of(p->at, "inline noinline single_thread extern_fp waitfree hot cold opt")) {
            if (one_of(p->at, "heap stack recursion")) resource_limit(p, f);
            else if (one_of(p->at, "inline noinline single_thread extern_fp waitfree")) call_style(p, f);
            else if (one_of(p->at, "hot cold opt")) code_style(p, f);
            else if (take(p, "target")) {
                if (f->targets) error(p->at - 1, "duplicate CPU target");
                f->targets = cpu_list(p, false);
            }
            else if (one_of(p->at, "pure effects")) effect_bound(p, f);
            else if (is(p->at, "instances")) instance_limit(p, f);
            else {
                *tail = clause(p, false);
                tail = &(*tail)->next;
            }
        }
        if (f->inlining == INLINE_CALL && (f->stack || f->recursion || (f->heap && !f->heap_static)))
            error(f->name, "inline cannot preserve a per-call runtime resource limit");
    }
    index_function(p->module, f);
    if (!restore_body(p->program, f, &p->at, p->end)) {
        f->body = block(p);
        f->end = p->at;
    }
    if (f->cpu_regions) p->program->cpu_regions = true;
    p->function = owner;
    return f;
}

Node *parse_block(Program *program, Function *f, Token *open) {
    Parser parser = {.at = open, .end = f->end, .module = f->module, .program = program, .function = f};
    Node *body = block(&parser);
    if (parser.at != f->end) error(parser.at, "unexpected end of function body");
    return body;
}

static void directive(Parser *p, Token *t) {
    for (unsigned i = t->start; i > 0 && t->source->bytes[i - 1] != '\n'; --i) {
        char c = t->source->bytes[i - 1];
        if (c != ' ' && c != '\t') error(t, "directive must begin a line");
    }
    bool qualified = take(p, "import");
    if (!qualified && !take(p, "from")) unsupported(p->at, "directive");
    Module *module = NULL;
    Token *path = p->at;
    Token *standard = NULL;
    if (take(p, "<")) {
        standard = p->at;
        if (take(p, "db")) p->program->has_context = true;
        else if (!take(p, "stdio") && !take(p, "stdlib") && !take(p, "math") && !take(p, "notebook") &&
                 !take(p, "thread") && !take(p, "sched"))
            unsupported(p->at, "standard module");
        expect(p, ">");
    } else {
        if (path->kind != STRING) error(path, "expected a local import path");
        ++p->at;
        module = parse(p->program, import_path(p->program, path), path);
    }
    bool implicit = qualified && standard && boundary(p);
    if (!implicit) expect(p, qualified ? "as" : "import");
    do {
        Import *i = allocate(sizeof(Import));
        i->index = p->module->import_count++;
        i->module = module;
        i->standard = standard;
        i->qualified = qualified;
        i->alias = implicit ? standard : name(p, false);
        for (Import *j = p->module->imports; j; j = j->next) {
            if (is(i->alias, j->alias->text)) error(i->alias, "ambiguous import");
        }
        if (!qualified) {
            if (standard && is(standard, "sched") && !is(i->alias, "Scheduler"))
                unsupported(i->alias, "sched member");
            if (standard && is(standard, "thread") && !one_of(i->alias, "start join available"))
                unsupported(i->alias, "thread member");
            if (standard && is(standard, "db") && !is(i->alias, "memory")) unsupported(i->alias, "db member");
            if (standard && is(standard, "notebook") && !is(i->alias, "show")) unsupported(i->alias, "notebook member");
            if (standard && is(standard, "stdio") && !one_of(i->alias, "print read_line read_int stdin"))
                unsupported(i->alias, "stdio member");
            if (standard && is(standard, "stdlib") && !one_of(i->alias, "rand lwmalloc"))
                unsupported(i->alias, "stdlib member");
            if (standard && is(standard, "math") && !math_member(i->alias))
                unsupported(i->alias, "math member");
            if (module) {
                Token *unit = unit_declaration(module, i->alias);
                bool found = (unit && !private_name(unit)) || resolve_public(module, i->alias) ||
                             public_lemma(module, i->alias);
                for (Record *r = module->records; r; r = r->next) {
                    if (is(r->name, i->alias->text) && !private_name(r->name)) found = true;
                }
                TypeRule *rule = find_type_rule(module, i->alias);
                if (rule && rule->module == module && !private_name(rule->name)) {
                    import_type_rule(p->module, i, rule);
                    found = true;
                }
                int index;
                Record *r = find_variant(module, i->alias, &index);
                if (r && !private_name(r->name) && !private_name(r->fields[index].name)) found = true;
                if (!found) error(i->alias, "no public function, type or lemma with this name");
            }
        }
        i->next = p->module->imports;
        p->module->imports = i;
    } while (!qualified && take(p, ","));
    terminate(p);
}

static Token *union_keyword(Token *t) {
    if (is(t, "packed")) ++t;
    if (is(t, "union")) return t;
    if (one_of(t, "signed unsigned")) ++t;
    if (t->kind != NAME || !integer(type_name(t->text))) return NULL;
    Token *base = t++;
    if (is(base, "long") && is(t, "long")) ++t;
    if (one_of(base, "long short") && is(t, "int")) ++t;
    return is(t, "union") ? t : NULL;
}

static Token *model_header(Token *start, Token *end) {
    if (!is(start, "generic")) return NULL;
    unsigned depth = 0;
    for (Token *t = start + 1; t < end; ++t) {
        if (!depth && t->newline) {
            if (is(t, "private")) ++t;
            if (t >= end) return NULL;
            return one_of(t, "struct class dataclass") ? t : union_keyword(t);
        }
        if (one_of(t, "( [ {")) ++depth;
        if (one_of(t, ") ] }") && depth) --depth;
    }
    return NULL;
}

static void collect_types(Parser *p) {
    int depth = 0;
    size_t headers = 0;
    Token *model = NULL;
    for (Token *t = p->at; t < p->end; ++t) {
        if (t->kind == SYMBOL && t->length == 1) {
            switch (*t->text) {
            case '{':
                if (!depth && t != p->at && is(t - 1, ")")) ++headers;
                ++depth;
                break;
            case '(': case '[': ++depth; break;
            case '}': case ')': case ']': --depth; break;
            }
        }
        if (depth || t->kind != NAME || t[1].kind != NAME) continue;
        if (is(t, "generic")) model = model_header(t, p->end);
        if (is(t, "unit") && !t[1].newline &&
            (t == p->at || t->newline || one_of(t - 1, "; } private"))) {
            collect_unit(p->module, t + 1);
        } else if (one_of(t, "dataclass struct class union")) {
            if (find_type_rule(p->module, t + 1)) error(t + 1, "duplicate type '%s'", t[1].text);
            Record *r = new_record(p->module, t + 1);
            if (t == model) declare_model(p->program, r);
            r->dynamic = t != p->at && is(t - 1, "dyn") && is(t, "class");
        } else if (is(t, "type") && is(t + 2, "=")) {
            Token *last = t + 2;
            int group = 0;
            while (last + 1 < p->end) {
                if (!group && (is(last + 1, ";") || (last[1].newline &&
                    !is(last, "|") && !is(last, "=") && !is(last + 1, "|")))) break;
                ++last;
                if (is(last, "(")) ++group;
                if (is(last, ")")) --group;
            }
            bool distinct = t != p->at && is(t - 1, "distinct");
            Token *start = distinct ? t - 1 : t;
            if (start != p->at && is(start - 1, "private")) --start;
            declare_type_rule(p->module, t + 1, TYPE_LIST, start, last)->distinct = distinct;
            t = last;
        } else if (is(t, "comptime") && t + 2 < p->end && t[1].kind == NAME && is(t + 2, "(") &&
                   (t == p->at || t->newline || one_of(t - 1, "; }"))) {
            Token *close = after_parentheses(t + 2, p->end);
            if (!close || close + 1 >= p->end || !is(close, "type") || !is(close + 1, "{")) continue;
            Token *last = close + 1;
            int level = 1;
            while (level && last + 1 < p->end) {
                ++last;
                if (is(last, "{")) ++level;
                if (is(last, "}")) --level;
            }
            if (level) error(t, "unclosed comptime type function");
            for (TypeFunction *other = p->module->type_functions; other; other = other->next)
                if (is(other->name, t[1].text)) error(t + 1, "duplicate comptime type function '%s'", t[1].text);
            TypeFunction *f = allocate(sizeof(TypeFunction));
            *f = (TypeFunction){.name = t + 1, .params = t + 3, .body = close + 1, .end = last + 1,
                                .next = p->module->type_functions};
            p->module->type_functions = f;
            t = last;
        } else if (is(t, "interface") && is(t + 2, "{")) {
            Token *start = t;
            if (t != p->at && one_of(t - 1, "explicit sealed unsafe")) --start;
            RuleKind kind = is(start, "explicit") ? EXPLICIT_INTERFACE :
                            is(start, "sealed") ? SEALED_INTERFACE : STRUCTURAL;
            if (start != p->at && is(start - 1, "private")) --start;
            Token *last = t + 2;
            int level = 1;
            while (level && last + 1 < p->end) {
                ++last;
                if (is(last, "{")) ++level;
                if (is(last, "}")) --level;
            }
            if (level) error(t, "unclosed interface");
            declare_type_rule(p->module, t + 1, kind, start, last);
            t = last;
        }
    }
    Module *m = p->module;
    if (headers >= 16 && !m->names) {
        m->name_capacity = 32;
        while (m->name_capacity < headers * 2) m->name_capacity *= 2;
        m->names = allocate(m->name_capacity * sizeof(*m->names));
    }
    if (p->program->incremental) {
        m->path_prefix = allocate(sizeof(Hash));
        *m->path_prefix = hash_start();
        hash_string(m->path_prefix, m->source.path);
    }
}

static bool constant_default(Node *n) {
    if (n->kind == UNARY && is(n->token, "-")) n = n->a;
    if (n->kind == ARRAY) return !n->a;
    return n->kind == LITERAL && (n->token->kind == NUMBER || n->token->kind == REAL || n->token->kind == STRING ||
                                  is(n->token, "true") || is(n->token, "false") || is(n->token, "none"));
}

static Type default_type(Node *n) {
    Node *at = n->kind == UNARY ? n->a : n;
    if (at->kind != LITERAL) return UNKNOWN;
    if (at->token->kind == REAL) return F64;
    if (at->token->kind == STRING) return STR;
    if (at->token->kind == NUMBER) return I32;
    if (is(at->token, "none")) return UNKNOWN;
    return BOOL;
}

static void field_default(Parser *p, Record *r, Field *field, bool typed) {
    Token *site = p->at - 1;
    field->initial = expression(p, 1);
    if (!constant_default(field->initial))
        unsupported(site, "a field default other than a number, bool, string or empty list literal");
    bool none = field->initial->kind == LITERAL && is(field->initial->token, "none");
    if (none && typed) unsupported(site, "a none default for a typed field");
    if (!typed) {
        field->type = default_type(field->initial);
    }
    if (generic_record(r)) unsupported(site, "a field default in a generic record");
}

static void add_field(Parser *p, Record *r, bool hidden) {
    if (r->count == MAX_ARGS) error(p->at, "too many fields");
    if (p->at->kind == NAME && is(ahead(p, 1), "=")) {
        Token *field = name(p, false);
        field->file_local = hidden;
        for (int j = 0; j < r->count; ++j)
            if (is(field, r->fields[j].name->text)) error(field, "duplicate field");
        expect(p, "=");
        Field *slot = &r->fields[r->count++];
        *slot = (Field){.name = field, .scope = p->module};
        field_default(p, r, slot, false);
        return;
    }
    Type type = function_type_ahead(p, p->at) ? function_view(p) : parse_type(p);
    if (type == VOID) error(p->at, "void record field");
    Function *owner = generic_record(r) ? p->function : NULL;
    uint32_t shape = string(type) && is(p->at, "[") ? declared_shape(p, owner) : 0;
    Token *field = name(p, false);
    if (!shape && is(p->at, "[")) {
        if (!(type & TYPE_VARIABLE) && !integer(type) && !floating(type) && unqualified(type) != BOOL)
            unsupported(field, "non-scalar fixed array fields");
        shape = declared_shape(p, owner);
        type = list_type(field, type);
    }
    field->file_local = hidden;
    for (int j = 0; j < r->count; ++j)
        if (is(field, r->fields[j].name->text)) error(field, "duplicate field");
    r->fields[r->count++] = (Field){.type = type, .name = field, .scope = p->module, .shape = shape};
    if (take(p, "=")) {
        if (shape) unsupported(p->at - 1, "a default for a fixed array field");
        field_default(p, r, &r->fields[r->count - 1], true);
    }
}

static uint64_t variant_tag(Parser *p, Type type) {
    bool minus = take(p, "-");
    Token *token = p->at;
    if (token->kind != NUMBER) error(token, "expected an integer tag");
    ++p->at;
    char *digits = allocate(token->length + 1);
    size_t end = 0;
    for (size_t j = 0; j < token->length; ++j) {
        if (token->text[j] != '_') digits[end++] = token->text[j];
    }
    int base = 10;
    if (digits[0] == '0') base = digits[1] == 'x' ? 16 : digits[1] == 'b' ? 2 : digits[1] == 'o' ? 8 : 10;
    errno = 0;
    uint64_t value = strtoull(digits + (base == 10 ? 0 : 2), NULL, base);
    if (errno == ERANGE || (minus && (!type || unsigned_type(type))) ||
        (type && value > (minus ? negative_limit(type) : maximum(type))))
        error(token, "union tag is outside its integer range");
    return minus ? -value : value;
}

static Token *union_body(Parser *p, bool hidden) {
    bool packed = take(p, "packed");
    Type type = is(p->at, "union") ? UNKNOWN : parse_type(p);
    expect(p, "union");
    Token *t = name(p, false);
    Record *r = find_record(p->module, t);
    if (!r || r->module != p->module) error(t, "invalid union definition");
    t->file_local = hidden;
    r->tag_type = type ? type : U8;
    r->packed = packed;
    expect(p, "{");
    r->fields = allocate(sizeof(Field) * MAX_ARGS);
    bool specified = false;
    while (!take(p, "}")) {
        if (take(p, ";")) continue;
        if (r->count == MAX_ARGS) unsupported(p->at, "more than 64 union variants");
        bool local = take(p, "private");
        bool separate = take(p, "separate");
        Token *variant = name(p, false);
        variant->file_local = local;
        if (find_variant(p->module, variant, NULL) || find_record(p->module, variant) ||
            type_name(variant->text) || is(variant, "ok"))
            error(variant, "duplicate or reserved variant '%s'", variant->text);
        Record *payload = new_record(NULL, variant);
        payload->module = p->module;
        payload->defined = true;
        Function owner = {.module = p->module};
        Function *saved = p->function;
        if (generic_record(r)) {
            owner.scheme = method_scheme(r);
            for (unsigned j = 0; j < owner.scheme->count; ++j) owner.scheme->formals[j].anchor = -1;
            declare_model(p->program, payload);
            define_model(payload, owner.scheme);
            payload->application->variant = true;
            p->function = &owner;
        }
        payload->fields = allocate(MAX_ARGS * sizeof(Field));
        if (take(p, "(") && !take(p, ")")) {
            do add_field(p, payload, take(p, "private")); while (take(p, ",") && !is(p->at, ")"));
            expect(p, ")");
        }
        p->function = saved;
        bool assigned = take(p, "=");
        if (r->count && assigned != specified) error(variant, "specify every union tag or none");
        specified = assigned;
        uint64_t tag = assigned ? variant_tag(p, type) : (uint64_t)r->count;
        if (!type && tag > maximum(r->tag_type))
            r->tag_type = tag <= UINT16_MAX ? U16 : tag <= UINT32_MAX ? U32 : U64;
        for (int j = 0; j < r->count; ++j)
            if (r->fields[j].tag == tag) error(variant, "duplicate union tag");
        r->fields[r->count++] = (Field){.name = variant, .type = payload->type, .tag = tag, .separate = separate};
        if (p->program->documentation) {
            Token *end = p->at;
            for (int j = 0; j < payload->count; ++j)
                if (private_name(payload->fields[j].name)) end = variant + 1;
            doc_declaration(p->program->documentation, variant, end, variant, t, NULL);
        }
        if (!take(p, ",")) terminate(p);
    }
    if (!r->count) error(t, "a union needs at least one variant");
    r->fixed_tag = type || packed || specified;
    r->defined = true;
    return t;
}

static void linear_header(Parser *p) {
    Token *t = p->at++;
    expect(p, "(");
    Destroyer *head = NULL, **tail = &head;
    bool failure = false;
    do {
        Destroyer *d = allocate(sizeof(Destroyer));
        if (is(p->at, "fail") && is(ahead(p, 1), "=")) {
            if (failure) error(p->at, "duplicate failure destroyer");
            p->at += 2;
            failure = d->failure = true;
        }
        d->name = name(p, false);
        for (Destroyer *other = head; other; other = other->next)
            if (is(d->name, other->name->text)) error(d->name, "duplicate destroyer");
        *tail = d;
        tail = &d->next;
    } while (take(p, ","));
    expect(p, ")");
    if (!one_of(p->at, "struct class dataclass")) error(t, "linear requires a record declaration");
    Record *r = find_record(p->module, ahead(p, 1));
    if (!r || r->module != p->module) error(t, "expected a linear type name");
    r->destroyers = head;
}

static bool resume_call(Node *n, Token *k) {
    if (n && (n->kind == EVAL || n->kind == BECOME)) n = n->a;
    return n && n->kind == CALL && n->a && n->a->kind == IDENT && !n->a->name && is(n->a->token, k->text) &&
           !n->name;
}

static Node *resumed(Node *call) {
    if (call->kind == EVAL || call->kind == BECOME) call = call->a;
    Node *result = node(RETURN, call->token);
    if (!call->b) return result;
    if (call->b->next || call->b->name || call->b->a->kind == SPREAD)
        error(call->token, "a continuation is resumed with at most one value");
    result->a = call->b->a;
    return result;
}

static Token *derived_token(Token *site, const char *text);

static void abortive_bare(Node *n) {
    for (; n; n = n->next) {
        if (n->kind == LAMBDA) continue;
        if (n->kind == RETURN && n->a && n->a->kind == LITERAL && is(n->a->token, "none")) n->a = NULL;
        abortive_bare(n->a);
        abortive_bare(n->b);
        abortive_bare(n->c);
        abortive_bare(n->d);
    }
}

static unsigned abortive_arm(Node **link, Token *k, Token *none) {
    unsigned resumes = 0;
    for (; *link; link = &(*link)->next) {
        Node *n = *link;
        if (n->kind == LAMBDA) continue;
        if (resume_call(n, k)) {
            if (n->next) error(n->token, "a continuation is resumed only as the last statement of its block");
            *link = resumed(n);
            return resumes + 1;
        }
        if (n->kind == RETURN) {
            if (n->a) error(n->token, "a handler arm returns only by resuming its continuation or with a bare return");
            n->a = node(LITERAL, none);
            continue;
        }
        resumes += abortive_arm(&n->a, k, none) + abortive_arm(&n->b, k, none) + abortive_arm(&n->c, k, none) +
                   abortive_arm(&n->d, k, none);
    }
    return resumes;
}

static Function **handler_arms(Parser *p, Record *r, Function **tail) {
    Token *open = ++p->at;
    expect(p, "{");
    if (r->arms) error(open - 1, "duplicate handle block");
    if (generic_record(r)) unsupported(open - 1, "a handle block in a generic record");
    HandlerArm **arms = &r->arms;
    while (!take(p, "}")) {
        if (take(p, ";")) continue;
        if (p->at->kind == END) error(open, "unclosed handle block");
        Token *operation = name(p, false);
        for (HandlerArm *other = r->arms; other; other = other->next)
            if (is(other->operation, operation->text)) error(operation, "duplicate handler arm '%s'", operation->text);
        Function *f = allocate(sizeof(Function));
        f->start = operation;
        f->module = p->module;
        f->handler_owner = r;
        f->name = allocate(sizeof(Token));
        *f->name = *operation;
        f->name->text = format("%s.%s", r->name->text, operation->text);
        f->name->length = (uint32_t)strlen(f->name->text);
        Function *owner = p->function;
        p->function = f;
        if (!is(p->at, "(")) error(p->at, "expected '(' after the operation '%s'", operation->text);
        parameters(p, f);
        expect(p, ",");
        Token *k = name(p, false);
        expect(p, "=>");
        Token *first = p->at;
        Node *last;
        unsigned resumes = 1;
        if (is(p->at, "{")) {
            f->body = block(p);
            Node **at = &f->body->a;
            while (*at && (*at)->next) at = &(*at)->next;
            last = *at;
            bool leaves = false;
            unsigned named = 0, called = 0;
            for (Token *scan = first; scan < p->at; ++scan) {
                if (scan->kind == NAME && is(scan, k->text)) {
                    ++named;
                    if (is(scan + 1, "(") && (scan == first || !is(scan - 1, "."))) ++called;
                }
                leaves |= is(scan, "return");
            }
            if (named > called) {
                f->keeps = true;
                f->continuation = k;
                resumes = named;
            } else if (resume_call(last, k) && named == 1 && !leaves) *at = resumed(last);
            else {
                f->abortive = true;
                resumes = abortive_arm(&f->body->a, k, derived_token(first, "none"));
                Node *end = f->body->a;
                while (end && end->next) end = end->next;
                if (!resumes) {
                    f->drops = true;
                    abortive_bare(f->body->a);
                } else if (!end || end->kind != RETURN) {
                    Node *dropped = node(RETURN, p->at - 1);
                    dropped->a = node(LITERAL, derived_token(p->at - 1, "none"));
                    if (end) end->next = dropped;
                    else f->body->a = dropped;
                }
            }
        } else {
            last = expression(p, 1);
            if (!resume_call(last, k)) unsupported(first, "a handler arm that does not end by resuming its continuation");
            f->body = node(BLOCK, first);
            f->body->a = resumed(last);
        }
        f->end = p->at;
        p->function = owner;
        unsigned uses = 0;
        for (Token *at = first; at < f->end; ++at)
            if (at->kind == NAME && is(at, k->text)) ++uses;
        if (uses != resumes) unsupported(k, "a continuation used other than to resume it");
        HandlerArm *arm = allocate(sizeof(HandlerArm));
        *arm = (HandlerArm){.operation = operation, .function = f};
        *arms = arm;
        arms = &arm->next;
        *tail = f;
        tail = &f->next;
        terminate(p);
    }
    if (!r->arms) error(open, "a handle block needs at least one arm");
    return tail;
}

static Token *derived_token(Token *site, const char *text) {
    Token *t = allocate(sizeof(Token));
    *t = *site;
    t->kind = NAME;
    t->text = (char *)text;
    t->length = (uint32_t)strlen(text);
    return t;
}

static int handler_field(Record *r, Token *name) {
    if (name->kind != NAME) return -1;
    for (int j = 0; j < r->count; ++j)
        if (is(name, r->fields[j].name->text)) return j;
    return -1;
}

static Node *state_call(Record *r, int field, Token *site, const char *action, Node *stored) {
    Node *cell = node(IDENT, derived_token(site, r->handler_state[field]->name->text));
    Node *call = node(METHOD, derived_token(site, "."));
    call->a = cell;
    call->name = derived_token(site, action);
    Node *order = node(ARGUMENT, site);
    order->a = node(IDENT, derived_token(site, "relaxed"));
    if (stored) {
        call->b = node(ARGUMENT, site);
        call->b->a = stored;
        call->b->next = order;
    } else call->b = order;
    return call;
}

static Node *state_access(Record *r, Function *arm, Node *n) {
    if (!n) return NULL;
    if (n->kind == LAMBDA) return n;
    if ((n->kind == ASSIGN || n->kind == UPDATE) && n->a && n->a->kind == IDENT) {
        int field = handler_field(r, n->a->token);
        if (field >= 0 && r->handler_state[field]) {
            if (n->kind == ASSIGN && (n->type || n->mode || n->name))
                error(n->a->token, "a handler arm cannot declare a local named after the field '%s'", n->a->token->text);
            Node *stored = state_access(r, arm, n->b);
            if (n->kind == UPDATE) {
                Node *sum = node(BINARY, n->token);
                sum->mode = n->mode;
                sum->a = state_call(r, field, n->a->token, "load", NULL);
                if (stored) sum->b = stored;
                else {
                    Token *one = derived_token(n->token, "1");
                    one->kind = NUMBER;
                    sum->b = node(LITERAL, one);
                }
                stored = sum;
            }
            Node *statement = node(EVAL, n->token);
            statement->a = state_call(r, field, n->a->token, "store", stored);
            statement->next = n->next ? state_access(r, arm, n->next) : NULL;
            return statement;
        }
    }
    if (n->kind == IDENT && handler_field(r, n->token) >= 0 && r->handler_state[handler_field(r, n->token)]) {
        Node *load = state_call(r, handler_field(r, n->token), n->token, "load", NULL);
        load->next = state_access(r, arm, n->next);
        return load;
    }
    n->a = state_access(r, arm, n->a);
    n->b = state_access(r, arm, n->b);
    n->c = state_access(r, arm, n->c);
    n->d = state_access(r, arm, n->d);
    n->bound = state_access(r, arm, n->bound);
    n->next = state_access(r, arm, n->next);
    return n;
}

static void helper_call(Record *r, Node *n) {
    if (n->kind != CALL || !n->a || n->a->kind != IDENT || n->name) return;
    for (Function *f = r->helpers; f; f = f->helper_next)
        if (is(n->a->token, f->helper_of->name->text)) {
            n->a->token = derived_token(n->a->token, f->name->text);
            return;
        }
}

static void helper_calls(Record *r, Node *n) {
    for (; n; n = n->next) {
        if (n->kind == LAMBDA) continue;
        helper_call(r, n);
        helper_calls(r, n->a);
        helper_calls(r, n->b);
        helper_calls(r, n->c);
        helper_calls(r, n->d);
        helper_calls(r, n->bound);
    }
}

static Function **handler_helpers(Parser *p, Record *r, Function **at, Function **tail) {
    if (!r->arms) return tail;
    Function **link = &r->helpers;
    for (; *at; at = &(*at)->next) {
        Function *f = *at;
        if (f->receiver != r || !instance_method(f) || f->test || f->example) continue;
        if (f->scheme || generic_record(r)) unsupported(f->name, "a generic method in a handler");
        Function *helper = allocate(sizeof(Function));
        *helper = *f;
        helper->receiver = NULL;
        helper->helper_of = f;
        helper->handler_owner = r;
        helper->name = derived_token(f->name, format("%s.%s", r->name->text, f->name->text));
        helper->params = f->params + 1;
        helper->count = f->count - 1;
        index_function(p->module, helper);
        *link = helper;
        link = &helper->helper_next;
        *at = helper;
        if (tail == &f->next) tail = &helper->next;
    }
    return tail;
}

static void handler_state(Parser *p, Record *r) {
    for (HandlerArm *arm = r->arms; arm; arm = arm->next) helper_calls(r, arm->function->body);
    for (Function *f = r->helpers; f; f = f->helper_next) helper_calls(r, f->body);
    if (!r->arms || !r->count) return;
    r->handler_state = allocate((size_t)r->count * sizeof(AtomicCell *));
    for (int j = 0; j < r->count; ++j) {
        Field *field = &r->fields[j];
        Type type = unqualified(field->type);
        if (!type && field->initial) continue;
        Type leaf = list_leaf(type);
        if (list_depth(type) == 1 && (integer(leaf) || leaf == BOOL) && field->initial && field->initial->kind == ARRAY &&
            !field->shape)
            continue;
        if ((!integer(type) && type != BOOL) || field->shape)
            unsupported(field->name, "handler state other than integer and bool fields");
        AtomicCell *cell = allocate(sizeof(AtomicCell));
        *cell = (AtomicCell){.name = derived_token(field->name, format("%s.%s", r->name->text, field->name->text)),
                             .type = type, .next = p->module->atomics};
        p->module->atomics = cell;
        r->handler_state[j] = cell;
    }
    for (HandlerArm *arm = r->arms; arm; arm = arm->next) {
        Function *f = arm->function;
        for (int j = 0; j < f->count; ++j)
            if (handler_field(r, f->params[j].name) >= 0)
                error(f->params[j].name, "an arm parameter cannot shadow the handler field '%s'", f->params[j].name->text);
        f->body = state_access(r, f, f->body);
    }
    for (Function *f = r->helpers; f; f = f->helper_next) {
        for (int j = 0; j < f->count; ++j)
            if (handler_field(r, f->params[j].name) >= 0)
                error(f->params[j].name, "a parameter cannot shadow the handler field '%s'", f->params[j].name->text);
        f->body = state_access(r, f, f->body);
    }
}

static Function **record_body(Parser *p, Function **tail, bool hidden) {
    Function **declared = tail;
    Token *kind = p->at++;
    Token *t = name(p, false);
    Record *r = find_record(p->module, t);
    if (!r || r->module != p->module) error(t, "invalid record definition");
    t->file_local = hidden;
    r->dataclass = is(kind, "dataclass");
    r->plain = is(kind, "struct");
    if (take(p, "extends")) {
        Token *base = name(p, false);
        r->base = find_record(p->module, base);
        if (!r->base) error(base, "unknown base class '%s'", base->text);
        if (generic_record(r) || generic_record(r->base)) unsupported(base, "inheritance involving generic records");
        if (p->program->querying) base->record_use = true;
    }
    if (take(p, "implements")) {
        do {
            if (is(p->at, "unsafe")) unsupported(p->at, "unsafe interface implementations");
            Token *site = name(p, false);
            TypeRule *rule = use_type_rule(p->module, site);
            if (rule && rule->kind != STRUCTURAL && is(kind, "struct"))
                error(site, "an explicit implementation requires a class or dataclass");
            implements_rule(r, site, rule);
        } while (take(p, ","));
    }
    expect(p, "{");
    r->fields = allocate(MAX_ARGS * sizeof(Field));
    Node **invariants = &r->invariants;
    Token *subject = NULL;
    while (!take(p, "}")) {
        if (take(p, ";")) continue;
        if (p->at == p->end) error(t, "unclosed record");
        Token *first = p->at;
        Function *method = NULL;
        bool local = take(p, "private");
        if (is(p->at, "links") && ahead(p, 1)->kind == NAME) {
            if (local || !is(kind, "struct") || generic_record(r))
                error(first, "links require an ordinary struct");
            ++p->at;
            LinkPair *pair = allocate(sizeof(*pair));
            pair->left = name(p, false);
            expect(p, "<");
            expect(p, "->");
            pair->right = name(p, false);
            if (take(p, ".")) {
                Token *type = pair->right;
                Record *peer = find_record(p->module, type);
                if (!peer || peer->module != p->module || generic_record(peer))
                    error(type, "a reciprocal link requires a struct in the same module");
                if (p->program->querying) type->record_use = true;
                pair->right = name(p, false);
                if (peer != r) {
                    pair->peer = peer;
                    LinkPair *inverse = allocate(sizeof(*inverse));
                    *inverse = (LinkPair){.left = pair->right, .right = pair->left, .peer = r, .next = peer->links};
                    peer->links = inverse;
                }
            }
            pair->next = r->links;
            r->links = pair;
            terminate(p);
            subject = NULL;
        } else if (is(p->at, "invariant") || (is(p->at, "prove") && is(ahead(p, 1), "invariant"))) {
            if (local) error(p->at, "invariants cannot have a visibility modifier");
            p->program->has_invariants = true;
            *invariants = clause(p, true);
            invariants = &(*invariants)->next;
            terminate(p);
            subject = NULL;
        } else if (is(p->at, "handle") && is(ahead(p, 1), "{")) {
            if (local) error(first, "a handle block cannot have a visibility modifier");
            tail = handler_arms(p, r, tail);
            subject = NULL;
        } else if (is(p->at, "test") || example_header(p) || simulation_header(p)) {
            *tail = method = function(p, NULL, local, subject);
            subject = (*tail)->example;
            tail = &(*tail)->next;
        } else if (constructor_name(p, r) || header(p)) {
            *tail = method = function(p, r, local, NULL);
            subject = (*tail)->name;
            tail = &(*tail)->next;
        } else {
            add_field(p, r, local);
            subject = r->fields[r->count - 1].name;
            terminate(p);
        }
        if (p->program->documentation && subject)
            doc_declaration(p->program->documentation, first, p->at, subject, t, method);
    }
    r->defined = true;
    if (!r->arms)
        for (int j = 0; j < r->count; ++j)
            if (!r->fields[j].type && r->fields[j].initial)
                error(r->fields[j].name, r->fields[j].initial->kind == ARRAY ? "an empty list field default needs a declared type" :
                      "a field that starts as none holds a handler's paused continuation, so it needs a handle block");
    for (Function *f = *declared; f; f = f->next) {
        if (f->receiver != r || !is_constructor(f) || !f->body) continue;
        for (int j = r->count - 1; j >= 0; --j) {
            Node *initial = r->fields[j].initial;
            if (!initial) continue;
            Node *store = node(ASSIGN, initial->token);
            store->a = node(IDENT, r->fields[j].name);
            store->b = initial;
            store->next = f->body->a;
            f->body->a = store;
        }
    }
    tail = handler_helpers(p, r, declared, tail);
    handler_state(p, r);
    return tail;
}

static Node *proof_method(Parser *p) {
    Token *method = name(p, false);
    Token *qualifier = NULL;
    if (!p->at->newline && take(p, ".")) {
        qualifier = method;
        method = name(p, false);
    }
    if (!p->at->newline && is(p->at, "(")) {
        Node *call = node(CALL, method);
        call->name = qualifier;
        call->a = node(IDENT, method);
        call->b = arguments(p, false);
        return call;
    }
    if (qualifier) error(method, "expected a lemma call");
    if (!quartz_method(method)) error(method, "unknown Quartz tactic '%s'", method->text);
    return node(IDENT, method);
}

static Function *lemma(Parser *p, bool hidden) {
    Function *f = allocate(sizeof(*f));
    f->start = p->at++;
    f->module = p->module;
    f->lemma = true;
    f->name = name(p, false);
    f->name->file_local = hidden;
    f->result = VOID;
    if (quartz_method(f->name)) error(f->name, "lemma name conflicts with a Quartz tactic");
    index_function(p->module, f);
    Function *owner = p->function;
    p->function = f;
    parameters(p, f);
    if (f->scheme || f->count > LINEAR_VARIABLES) error(f->name, "expected at most %d concrete lemma parameters",
                                                         LINEAR_VARIABLES);
    for (int i = 0; i < f->count; ++i) {
        Param arg = f->params[i];
        if ((!representable(arg.type) && arg.type != BOOL) || arg.shape || arg.copy || arg.value || arg.rest)
            error(arg.name, "lemma requires a fixed integer or boolean parameter");
    }
    Node **tail = &f->contracts;
    bool post = false;
    while (one_of(p->at, "requires ensures")) {
        if (is(p->at, "ensures")) post = true;
        else if (post) error(p->at, "requires must precede ensures");
        *tail = clause(p, false);
        tail = &(*tail)->next;
    }
    if (!post) error(f->name, "lemma needs an ensures clause");
    Node *body = f->body = node(BLOCK, p->at);
    if (take(p, "steps")) {
        Token *setting = p->at - 1;
        expect(p, "(");
        unsigned budget = resource_size(p, setting, false);
        if (!budget || budget > 100000000) error(setting, "expected 1 to 100000000 proof steps");
        body->mode = (int)budget;
        expect(p, ")");
    }
    expect(p, "{");
    tail = &body->a;
    unsigned steps = 0;
    while (take(p, "have")) {
        if (++steps > MAX_DEPTH) error(p->at - 1, "too many intermediate steps in lemma");
        Node *fact = *tail = node(ASSERT, p->at - 1);
        fact->mode = true;
        fact->a = expression(p, 1);
        expect(p, "by");
        fact->b = proof_method(p);
        terminate(p);
        tail = &fact->next;
    }
    if (!is(p->at, "hole")) expect(p, "by");
    body->b = proof_method(p);
    take(p, ";");
    expect(p, "}");
    f->end = p->at;
    p->function = owner;
    return f;
}

static CodeSection *open_section(Parser *p) {
    Token *site = p->at++;
    Token *start = p->at;
    do {
        expect(p, ".");
        if (p->at->kind != NAME || p->at->start != p->at[-1].end)
            error(p->at, "expected a section name starting with '.'");
        ++p->at;
    } while (is(p->at, ".") && p->at->start == p->at[-1].end);
    const char *section = slice(start->source->bytes + start->start, p->at[-1].end - start->start);
    bool executable = false;
    unsigned alignment = 0;
    while (!take(p, "{")) {
        Token *attribute = p->at;
        if (take(p, "exec")) {
            if (executable) error(attribute, "duplicate section attribute 'exec'");
            executable = true;
        } else if (take(p, "align")) {
            if (alignment) error(attribute, "duplicate section alignment");
            expect(p, "=");
            alignment = resource_size(p, attribute, true);
            if (!alignment || (alignment & (alignment - 1)))
                error(attribute, "section alignment must be a power of two");
            if (alignment >= (128u << 20)) error(attribute, "section alignment exceeds output size limit");
        } else if (one_of(attribute, "write nobits noalloc addr"))
            error(attribute, "section attribute '%s' is unavailable for executable code", attribute->text);
        else error(attribute, "expected 'exec', 'align' or a section body");
    }
    return declare_section(p->program, site, section, executable, alignment);
}

Module *parse(Program *program, char *path, Token *site) {
    char *file = resolve_source(program, path, site);
    cache_input(program, path, file);
    for (Module *m = program->modules; m; m = m->next) {
        if (!strcmp(file, m->source.path)) {
            if (m->loading) error(site, "cyclic import of '%s'", path);
            return m;
        }
    }
    if (++program->module_count > MAX_FILES) error(site, "too many imported files");
    bool dependency = work_dependency(program, file, site);
    Module *m = read_module(program, file);
    m->next = program->modules;
    program->modules = m;
    m->loading = true;
    m->dependency = dependency;
    bool library = program->library || !strcmp(strrchr(file, '/') + 1, "lib.q");
    if (!m->tokens.count) m->tokens = lex(&m->source);
    Tokens tokens = m->tokens;
    Parser parser = {.at = tokens.data, .end = tokens.data + tokens.count - 1,
                     .module = m, .program = program};
    Parser *p = &parser;
    collect_types(p);
    if (program->jobs > 1 && is(p->at, "#")) read_imports(program, m);
    Function *main = allocate(sizeof(Function));
    main->implicit = true;
    main->module = m;
    main->body = node(BLOCK, p->at);
    main->name = allocate(sizeof(Token));
    *main->name = *p->at;
    main->name->text = "main";
    main->name->length = 4;
    main->name->kind = NAME;
    Node **tail = &main->body->a;
    Function **functions = &m->functions;
    bool explicit_main = false;
    bool declarations = false;
    CodeSection *section = NULL;
    Token *section_start = NULL;
    Token *subject = NULL;
    while (p->at != p->end) {
        if (take(p, ";")) continue;
        Token *first = p->at;
        Token *previous = subject;
        Function *declaration = NULL;
        subject = NULL;
        if (section && take(p, "}")) {
            if (m->source.book) notebook_complete(section_start, p->at);
            section = NULL;
            continue;
        }
        if (is(first, "section") && first->end < ahead(p, 1)->start &&
            (is(ahead(p, 1), ".") || ahead(p, 1)->kind == NAME)) {
            if (section) error(first, "sections cannot be nested");
            section_start = first;
            section = open_section(p);
            declarations = true;
            continue;
        }
        if (section && is(first, "apply")) error(first, "expected a function in an executable section");
        if (take(p, "apply")) {
            Scope *scope = settings(p, p->at - 1, false);
            if (!is(p->at, "{")) {
                if (m->defaults) error(scope->token, "duplicate file-level apply");
                if (declarations) error(scope->token, "file-level apply must precede all declarations");
                m->defaults = scope;
                terminate(p);
            } else {
                if (site || library) error(scope->token, "top-level statement outside executable root");
                p->function = main;
                if (!main->start) main->start = scope->token;
                *tail = apply_block(p, scope);
                main->end = p->at;
                tail = &(*tail)->next;
                declarations = true;
            }
            if (m->source.book) notebook_complete(first, p->at);
            continue;
        }
        if (!is(p->at, "#")) declarations = true;
        bool hidden = take(p, "private");
        if (hidden && is(p->at, "private")) error(p->at, "duplicate private modifier");
        if (section && !header(p) && !is(p->at, "test") && !example_header(p) && !simulation_header(p))
            error(p->at, "expected a function in an executable section");
        if (take(p, "#")) {
            if (hidden) error(p->at - 1, "only declarations can be private");
            if (m->defaults) error(p->at, "imports must precede file-level apply");
            directive(p, p->at - 1);
        } else if (is(p->at, "lemma") && ahead(p, 1)->kind == NAME && !ahead(p, 1)->newline) {
            if (section) error(p->at, "lemma cannot have a code section");
            Function *f = lemma(p, hidden);
            subject = f->name;
            f->next = m->lemmas;
            m->lemmas = f;
        } else if (is(p->at, "unit") && ahead(p, 1)->kind == NAME && !ahead(p, 1)->newline) {
            ++p->at;
            subject = name(p, false);
            subject->file_local = hidden;
            p->at = resolve_unit(p->program, m, subject);
            terminate(p);
        } else if (is(p->at, "atomic")) {
            Node *n = atomic_declaration(p);
            subject = n->name;
            subject->file_local = hidden;
            AtomicCell *cell = allocate(sizeof(AtomicCell));
            *cell = (AtomicCell){.name = subject, .value = n->a, .type = n->type, .next = m->atomics};
            m->atomics = cell;
            terminate(p);
        } else if (is(p->at, "comptime") && ahead(p, 1)->kind == NAME && is(ahead(p, 2), "(") &&
                   type_function(m, ahead(p, 1))) {
            p->at = type_function(m, ahead(p, 1))->end;
            terminate(p);
            subject = NULL;
        } else if ((is(p->at, "distinct") && is(ahead(p, 1), "type")) ||
                   (is(p->at, "type") && ahead(p, 1)->kind == NAME)) {
            if (take(p, "distinct") && ahead(p, 1)->kind != NAME) error(p->at, "expected a type name");
            ++p->at;
            Token *site_name = name(p, false);
            TypeRule *rule = find_type_rule(m, site_name);
            if (!rule || rule->name != site_name) error(site_name, "expected a type alias declaration");
            site_name->file_local = hidden;
            resolve_alias(p, rule);
            p->at = rule->end;
            terminate(p);
            subject = site_name;
        } else if (is(p->at, "interface") ||
                   (one_of(p->at, "explicit sealed unsafe") && is(ahead(p, 1), "interface"))) {
            if (is(p->at, "unsafe")) unsupported(p->at, "unsafe interfaces");
            if (one_of(p->at, "explicit sealed")) ++p->at;
            expect(p, "interface");
            Token *site_name = name(p, false);
            TypeRule *rule = find_type_rule(m, site_name);
            if (!rule || rule->name != site_name) error(site_name, "expected an interface body");
            site_name->file_local = hidden;
            interface_body(p, rule);
            subject = site_name;
        } else if (model_header(p->at, p->end)) {
            if (section) error(p->at, "expected a function in an executable section");
            Function owner = {.module = m, .start = p->at++};
            Function *saved = p->function;
            p->function = &owner;
            generic_header(p, &owner, true);
            if (take(p, "private")) {
                if (hidden) error(p->at - 1, "duplicate private modifier");
                hidden = true;
            }
            subject = model_header(owner.start, p->end) + 1;
            Record *r = find_record(m, subject);
            if (!generic_record(r)) error(subject, "expected a generic record declaration");
            define_model(r, owner.scheme);
            if (is(subject - 1, "union")) union_body(p, hidden);
            else functions = record_body(p, functions, hidden);
            p->function = saved;
        } else if (is(p->at, "reorder") && one_of(ahead(p, 1), "struct class dataclass union")) {
            Token *modifier = p->at++;
            if (!is(p->at, "struct")) error(modifier, "reorder requires a struct");
            subject = ahead(p, 1);
            if (!hidden && !private_name(subject)) error(modifier, "reorder requires a file-local struct");
            functions = record_body(p, functions, hidden);
            Record *r = find_record(p->module, subject);
            if (r->base) error(modifier, "reorder cannot change an inherited field layout");
            r->reorder = true;
        } else if (union_keyword(p->at)) {
            subject = union_body(p, hidden);
        } else if (is(p->at, "linear") && is(ahead(p, 1), "(")) {
            linear_header(p);
            subject = ahead(p, 1);
            functions = record_body(p, functions, hidden);
        } else if (layout_prefix(p, true)) {
            uint8_t layout = take_layout(p);
            take(p, "dyn");
            if (!one_of(p->at, "class dataclass")) error(p->at, "a default layout requires a class or dataclass");
            Record *r = find_record(m, ahead(p, 1));
            if (!r || r->module != m) error(p->at, "invalid record definition");
            r->row_layout = layout;
            functions = record_body(p, functions, hidden);
        } else if (one_of(p->at, "dataclass struct class") || (is(p->at, "dyn") && is(ahead(p, 1), "class"))) {
            take(p, "dyn");
            subject = ahead(p, 1);
            functions = record_body(p, functions, hidden);
        } else if (one_of(p->at, "test property_generator") || example_header(p) || simulation_header(p) || header(p)) {
            Function *f = function(p, NULL, hidden, previous);
            if (section) section_member(section, f);
            declaration = f;
            subject = f->test ? f->example : f->name;
            if (!f->test && is(f->name, "main")) {
                if (library) error(f->name, "library cannot declare main");
                explicit_main = true;
            }
            *functions = f;
            functions = &f->next;
        } else {
            if (hidden) error(p->at, "only declarations can be private");
            if (site || library) error(p->at, "top-level statement outside executable root");
            p->function = main;
            if (!main->start) main->start = p->at;
            *tail = statement(p);
            if ((*tail)->kind == GOTO_LABEL) ++main->body->mode;
            main->end = p->at;
            tail = &(*tail)->next;
        }
        if (program->documentation && subject)
            doc_declaration(program->documentation, first, p->at, subject, NULL, declaration);
        if (m->source.book) notebook_complete(first, p->at);
    }
    if (section) error(section_start, "unclosed section");
    for (Import *i = m->imports; i; i = i->next) {
        if (resolve_lemma(m, i->alias)) error(i->alias, "lemma name conflicts with import");
        if (find_variant(m, i->alias, NULL)) error(i->alias, "variant conflicts with import");
        if (unit_declaration(m, i->alias)) error(i->alias, "unit conflicts with import");
        TypeRule *rule = find_type_rule(m, i->alias);
        if (rule && rule->module == m) error(rule->name, "type name conflicts with import");
        for (Record *r = m->records; r; r = r->next)
            if (is(r->name, i->alias->text)) error(r->name, "name conflicts with import");
        for (Function *f = m->functions; f; f = f->next) {
            if (!f->receiver && !f->test && is(f->name, i->alias->text)) error(f->name, "name conflicts with import");
        }
    }
    for (Function *f = m->functions; f; f = f->next) {
        if (!f->receiver && !f->test && (find_variant(m, f->name, NULL) || find_record(m, f->name) ||
                                          find_type_rule(m, f->name)))
            error(f->name, "function name conflicts with constructor");
    }
    if (main->body->a) {
        if (explicit_main) error(main->body->a->token, "cannot mix main with top-level statements");
        main->body->token = main->start;
        index_function(m, main);
        *functions = main;
    }
    m->loading = false;
    return m;
}
