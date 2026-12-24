#include "check.h"
#include "context.h"
#include "effects.h"
#include "incremental.h"
#include "usage.h"

typedef struct {
    Token *name;
    TypeRule *rule;
    Import *import;
} NamedRule;

typedef struct TypeRules {
    NamedRule *table;
    size_t capacity, count;
    Digest fingerprint;
} TypeRules;

typedef struct Implementation {
    TypeRule *rule;
    Token *site;
    struct Implementation *next;
} Implementation;

typedef struct {
    Type type;
    unsigned profile;
    Context *context;
} Match;

typedef struct Matches {
    Match *table;
    size_t capacity, count;
} Matches;

typedef struct TypeCheck {
    TypeRule *rule;
    Token *site;
    Function *signature;
    Instance *method;
    struct TypeCheck *next;
} TypeCheck;

static NamedRule *rule_position(TypeRules *rules, Token *name) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < name->length; ++i)
        h = (h ^ (unsigned char)name->text[i]) * UINT64_C(1099511628211);
    size_t mask = rules->capacity - 1;
    size_t at = (h ^ (h >> 32)) & mask;
    while (rules->table[at].name && !is(name, rules->table[at].name->text))
        at = (at + 1) & mask;
    return &rules->table[at];
}

TypeRule *find_type_rule(Module *module, Token *name) {
    if (!module->type_rules || name->kind != NAME) return NULL;
    return rule_position(module->type_rules, name)->rule;
}

TypeRule *use_type_rule(Module *module, Token *name) {
    if (!module->type_rules || name->kind != NAME) return NULL;
    NamedRule *entry = rule_position(module->type_rules, name);
    if (entry->import) {
        entry->import->used = true;
        name->type_use = true;
    }
    return entry->rule;
}

static TypeRules *add_rule(Module *module, NamedRule entry) {
    if (type_name(entry.name->text) || find_record(module, entry.name))
        error(entry.name, "duplicate type '%s'", entry.name->text);
    if (!module->type_rules) module->type_rules = allocate(sizeof(TypeRules));
    TypeRules *rules = module->type_rules;
    if (rules->count * 2 >= rules->capacity) {
        size_t n = rules->capacity;
        NamedRule *old = rules->table;
        rules->capacity = n ? n * 2 : 8;
        rules->table = allocate(rules->capacity * sizeof(NamedRule));
        for (size_t i = 0; i < n; ++i)
            if (old[i].name) *rule_position(rules, old[i].name) = old[i];
    }
    NamedRule *slot = rule_position(rules, entry.name);
    if (slot->name) error(entry.name, "duplicate type '%s'", entry.name->text);
    *slot = entry;
    ++rules->count;
    return rules;
}

TypeRule *declare_type_rule(Module *module, Token *name, RuleKind kind, Token *start, Token *end) {
    TypeRule *rule = allocate(sizeof(TypeRule));
    rule->module = module;
    rule->name = name;
    rule->kind = kind;
    TypeRules *rules = add_rule(module, (NamedRule){name, rule, NULL});
    Hash h = hash_start();
    hash_string(&h, "type declaration");
    hash_bytes(&h, &rules->fingerprint, sizeof(Digest));
    hash_tokens(&h, start, end + 1);
    rules->fingerprint = hash_end(&h);
    return rule;
}

void import_type_rule(Module *module, Import *item, TypeRule *rule) {
    TypeRules *rules = add_rule(module, (NamedRule){item->alias, rule, item});
    Hash h = hash_start();
    hash_string(&h, "type import");
    hash_bytes(&h, &rules->fingerprint, sizeof(Digest));
    hash_string(&h, item->alias->text);
    hash_string(&h, item->module->source.path);
    hash_bytes(&h, &item->module->type_rules->fingerprint, sizeof(Digest));
    rules->fingerprint = hash_end(&h);
}

void hash_type_rules(Hash *hash, Module *module) {
    unsigned char defined = module->type_rules != NULL;
    hash_bytes(hash, &defined, 1);
    if (defined) hash_bytes(hash, &module->type_rules->fingerprint, sizeof(Digest));
}

bool declares_interface(const Record *r, const TypeRule *rule) {
    for (Implementation *it = r ? r->implements : NULL; it; it = it->next)
        if (it->rule == rule) return true;
    return false;
}

void implements_rule(Record *r, Token *site, TypeRule *rule) {
    if (!rule || rule->kind == TYPE_LIST) error(site, "expected an interface name");
    if (rule->kind == SEALED_INTERFACE && r->module != rule->module)
        error(site, "sealed interface '%s' can only be implemented in its declaring file", site->text);
    if (declares_interface(r, rule)) error(site, "duplicate implementation of '%s'", site->text);
    Implementation *item = allocate(sizeof(Implementation));
    *item = (Implementation){rule, site, r->implements};
    r->implements = item;
}

static Match *match_position(Matches *matches, Match key) {
    uint64_t h = (key.type | ((uint64_t)key.profile << 32)) * UINT64_C(0x9e3779b97f4a7c15) ^
                 ((uintptr_t)key.context >> 4);
    size_t mask = matches->capacity - 1;
    size_t at = (h ^ (h >> 32)) & mask;
    while (matches->table[at].type &&
           (matches->table[at].type != key.type || matches->table[at].context != key.context ||
            matches->table[at].profile != key.profile))
        at = (at + 1) & mask;
    return &matches->table[at];
}

static bool verified(TypeRule *rule, Match key) {
    if (!rule->matches) rule->matches = allocate(sizeof(Matches));
    Matches *matches = rule->matches;
    if (matches->count * 2 >= matches->capacity) {
        Match *old = matches->table;
        size_t n = matches->capacity;
        matches->capacity = n ? n * 2 : 8;
        matches->table = allocate(matches->capacity * sizeof(Match));
        for (size_t i = 0; i < n; ++i)
            if (old[i].type) *match_position(matches, old[i]) = old[i];
    }
    Match *slot = match_position(matches, key);
    if (slot->type) return true;
    *slot = key;
    ++matches->count;
    return false;
}

static void require_field(TypeRule *rule, Function *signature, Type type, Token *site) {
    Record *r = record(type);
    Token *name = signature->name;
    if (r && !r->tag_type) {
        for (int j = 0; j < r->count; ++j) {
            Field field = r->fields[j];
            if (!field.name || !is(name, field.name->text)) continue;
            if (field.scope != rule->module && private_name(field.name)) break;
            if ((field.type | (type & TAINT)) != signature->result || signature->result_access)
                error(site, "field '%s' of %s does not match %s in %s", name->text, type_string(type),
                      type_string(signature->result), rule->name->text);
            return;
        }
    }
    error(site, "%s has no field '%s' required by %s", type_string(type), name->text, rule->name->text);
}

void check_interface_method(Program *p, TypeRule *rule, Token *site, Function *signature, Instance *method) {
    TypeCheck *check = allocate(sizeof(TypeCheck));
    *check = (TypeCheck){rule, site, signature, method, p->type_checks};
    p->type_checks = check;
}

static void require_method(Check *s, TypeRule *rule, Function *signature, Type type, Token *site) {
    Record *r = record(type);
    Token *name = signature->name;
    if (is(name, "len") && (sequence(type) || (r && r->tuple))) {
        Type length = r && r->tuple ? I32 : I32 | (type & TAINT);
        if (signature->count || signature->result != length)
            error(site, "len() of %s does not match %s", type_string(type), rule->name->text);
        return;
    }
    Function *method = r ? find_method(r, name) : NULL;
    if (!method || accessor(method) != accessor(signature) || updates_receiver(method) ||
        (method->module != rule->module && private_name(method->name)))
        error(site, "%s has no '%s()' required by %s", type_string(type), name->text, rule->name->text);
    if (method->count != signature->count + 1)
        error(site, "method '%s' has the wrong parameter count for %s", name->text, rule->name->text);
    bool applied = generic_record(method->receiver) && record_model(r) == method->receiver;
    if (method->scheme && (!applied || method->scheme->dimensions))
        unsupported(site, "constrained methods implementing an interface");
    for (Node *c = method->contracts; c; c = c->next)
        if (is(c->token, "requires")) error(site, "method '%s' adds a precondition", name->text);
    Type args[MAX_ARGS];
    args[0] = applied ? type : method->receiver->type | (type & TAINT);
    for (int j = 1; j < method->count; ++j) {
        Param formal = signature->params[j - 1], arg = method->params[j];
        if (applied) {
            TypePattern pattern = method->scheme->parameters[j];
            if (pattern.rule) unsupported(site, "constrained methods implementing an interface");
            Type open = pattern.variable ? pattern.variable : pattern.application;
            if (open) arg.type = instantiate_type(site, open, (TypeBindings){method->scheme, r->application->arguments});
        }
        if ((arg.type && arg.type != formal.type) || !is(arg.name, formal.name->text) ||
            formal.copy != arg.copy || formal.rest != arg.rest || formal.shape != arg.shape ||
            arg.text_access > formal.text_access)
            error(site, "parameter '%s' of '%s' does not match %s", formal.name->text,
                  name->text, rule->name->text);
        args[j] = formal.type;
    }
    Dispatch *table = NULL;
    Instance *target = cpu_callee(s, method, args, &table, NULL, NULL);
    size_t count = table ? table->count : 1;
    for (size_t j = 0; j < count; ++j) {
        Instance *implementation = table ? table->targets[j] : target;
        check_interface_method(s->program, rule, site, signature, implementation);
    }
}

static const char *callable_name(Function *f) {
    if (f->owner) return format("the lambda at %u:%u", f->name->line, f->name->column);
    return format("'%s'", f->name->text);
}

static unsigned declared_outcomes(Function *f);

static bool returns_function_value(Type result, Type required) {
    Record *r = record(result);
    return r && r->callable && callable_view_rule(required);
}

static void require_view(TypeRule *rule, TypeRule *view, Token *site) {
    Function *signature = rule->members->signature, *f = view->members->signature;
    const char *bound = rule->name->text, *name = view->name->text;
    if (f->count != signature->count)
        error(site, "%s takes %d argument%s but %s passes %d", name, f->count, f->count == 1 ? "" : "s",
              bound, signature->count);
    for (int j = 0; j < f->count; ++j) {
        Type declared = signature->params[j].type, accepted = f->params[j].type;
        if (accepted != declared && !type_concrete_subtype(declared, accepted))
            error(site, "argument %d of %s takes %s, but %s passes %s", j + 1, name, type_string(accepted),
                  bound, type_string(declared));
        if (f->params[j].text_access > signature->params[j].text_access)
            error(site, "%s requires stronger access to argument %d than %s permits", name, j + 1, bound);
    }
    if (signature->result && f->result != signature->result)
        error(site, "%s returns %s but %s requires %s", name, type_string(f->result), bound,
              type_string(signature->result));
    if (f->result_access < signature->result_access)
        error(site, "%s weakens the result access required by %s", name, bound);
    unsigned missing = f->outcomes & ~signature->outcomes;
    if (missing)
        error(site, "%s can propagate an outcome that %s does not declare, add '%s' to its result", name,
              bound, missing & PANIC ? "panic" : missing & ERROR ? "err" : "?");
    unsigned typed = (signature->reason_mask & ERROR_MASK ? ERROR_MASK : 0) |
                     (signature->reason_mask & PANIC_MASK ? PANIC_MASK : 0);
    if (declared_outcomes(f) & typed & ~signature->reason_mask)
        error(site, "%s exceeds the failure types listed by %s", name, bound);
}

static Type callable_default_type(Function *f, int index, const Type *args, Type *bindings) {
    Node *expr = f->params[index].value;
    if (literal(expr) && !is(expr->token, "none")) {
        Type expected = bindings ? argument_context(f, index, bindings, expr) : UNKNOWN;
        return parse_literal(expr, expected, UNKNOWN).type;
    }
    if (expr->kind != IDENT) return UNKNOWN;
    int visible = f->count - f->captures;
    for (int j = 0; j < f->count; ++j) {
        if (j >= index && j < visible) continue;
        if (!is(expr->token, f->params[j].name->text)) continue;
        Type type = args[j];
        if (!(integer(type) || floating(type) || unqualified(type) == BOOL || string(type))) return UNKNOWN;
        Type expected = bindings ? argument_context(f, index, bindings, expr) : UNKNOWN;
        return !expected || type == expected ? type : UNKNOWN;
    }
    return UNKNOWN;
}

static Type require_callable(Check *s, TypeRule *rule, Type type, Token *site) {
    TypeRule *view = callable_view_rule(type);
    if (view) {
        require_view(rule, view, site);
        return view->members->signature->result;
    }
    Record *r = record(type);
    const char *bound = rule->name->text;
    if (!r || !r->callable) error(site, "%s requires a function value, got %s", bound, type_string(type));
    Function *f = r->callable, *signature = rule->members->signature;
    const char *name = callable_name(f);
    int visible = f->count - f->captures;
    if (visible < signature->count)
        error(site, "%s takes %d argument%s but %s passes %d", name, visible, visible == 1 ? "" : "s",
              bound, signature->count);
    Type args[MAX_ARGS];
    for (int j = 0; j < f->captures; ++j) args[visible + j] = capture_argument_type(r, j);
    Type *bindings = f->scheme && f->scheme->count ? allocate(f->scheme->count * sizeof(Type)) : NULL;
    for (int j = 0; j < visible; ++j) {
        Param param = f->params[j];
        if (param.rest || param.atomic || param.shape)
            unsupported(site, format("passing %s with a %s parameter through a function type", name,
                                     param.rest ? "rest" : param.atomic ? "atomic" : "fixed-size"));
        if (j >= signature->count) {
            if (!param.value)
                error(site, "%s needs an argument for '%s' that %s does not pass", name, param.name->text, bound);
            args[j] = param.type;
            if (!args[j]) {
                args[j] = callable_default_type(f, j, args, bindings);
                if (args[j] && f->scheme) check_argument(s, f, j, args[j], bindings, param.value->token);
            }
            if (!args[j])
                unsupported(site, format("an untyped default for '%s' beyond the arguments of %s",
                                         param.name->text, bound));
            continue;
        }
        Type declared = signature->params[j].type;
        if (param.type && param.type != declared && !type_concrete_subtype(declared, param.type))
            error(site, "parameter '%s' of %s takes %s, but %s passes %s", param.name->text, name,
                  type_string(param.type), bound, type_string(declared));
        args[j] = param.type ? param.type : declared;
        if (f->scheme) check_argument(s, f, j, args[j], bindings, site);
    }
    Context *context = s->context;
    s->context = r->callable_context;
    Dispatch *table = NULL;
    Instance *target = cpu_callee(s, f, args, &table, bindings, NULL);
    s->context = context;
    if (!signature->result) {
    } else if (target->result && target->result != NEVER && returns_function_value(target->result, signature->result))
        require_callable(s, callable_view_rule(signature->result), target->result, site);
    else if (target->result && target->result != NEVER && target->result != signature->result)
        error(site, "%s returns %s but %s requires %s", name, type_string(target->result), bound,
              type_string(signature->result));
    size_t count = table ? table->count : 1;
    for (size_t j = 0; j < count; ++j)
        check_interface_method(s->program, rule, site, signature, table ? table->targets[j] : target);
    return target->result;
}

static Type declared_argument(Type type, int index) {
    TypeRule *view = callable_view_rule(type);
    if (view) return index < view->members->signature->count ? view->members->signature->params[index].type : UNKNOWN;
    Record *r = record(type);
    if (!r || !r->callable || index >= r->callable->count - r->callable->captures) return UNKNOWN;
    return r->callable->params[index].type;
}

static void require_open_callable(Check *s, TypeRule *rule, Type type, Token *site, TypeBindings outer) {
    Function *signature = rule->members->signature;
    Function *concrete = allocate(sizeof(Function));
    *concrete = *signature;
    if (signature->count) {
        concrete->params = allocate((size_t)signature->count * sizeof(Param));
        memcpy(concrete->params, signature->params, (size_t)signature->count * sizeof(Param));
    }
    for (int j = 0; j < signature->count; ++j) {
        Type pattern = signature->params[j].type;
        Type t = instantiate_type(site, pattern, outer);
        Type declared = t ? UNKNOWN : declared_argument(type, j);
        if (declared) {
            bind_pattern(s, site, outer, pattern, declared);
            t = instantiate_type(site, pattern, outer);
        }
        if (!t)
            error(site, "%s needs the type of its argument %d from another argument or a typed parameter",
                  rule->name->text, j + 1);
        concrete->params[j].type = t;
    }
    concrete->result = instantiate_type(site, signature->result, outer);
    TypeMember *member = allocate(sizeof(TypeMember));
    *member = *rule->members;
    member->signature = concrete;
    TypeRule *fixed = allocate(sizeof(TypeRule));
    *fixed = *rule;
    fixed->members = member;
    fixed->open = false;
    fixed->matches = NULL;
    Type result = require_callable(s, fixed, type, site);
    if (!concrete->result) {
        if (!result || result == NEVER) error(site, "%s needs a result type to fix its generic result", rule->name->text);
        bind_pattern(s, site, outer, signature->result, result);
        concrete->result = instantiate_type(site, signature->result, outer);
    }
}

Function *callable_bound(Function *f, int index) {
    Scheme *scheme = f->scheme;
    if (!scheme || !scheme->parameters) return NULL;
    TypePattern pattern = scheme->parameters[index];
    TypeRule *rule = pattern.rule;
    if (!rule && pattern.variable && !list_depth(pattern.variable))
        rule = scheme->formals[variable_index(pattern.variable)].bound;
    return rule && rule->kind == CALLABLE ? rule->members->signature : NULL;
}

bool type_list_accepts(const TypeRule *rule, Type type) {
    unsigned lo = 0, hi = rule->count;
    while (lo < hi) {
        unsigned at = lo + (hi - lo) / 2;
        if (rule->types[at] == type) return true;
        if (rule->types[at] < type) lo = at + 1;
        else hi = at;
    }
    return false;
}

void require_type(Check *s, TypeRule *rule, Type type, Token *site) {
    if (!rule) return;
    if (rule->kind == CALLABLE) {
        if (!verified(rule, (Match){type, s->profile, s->context})) require_callable(s, rule, type, site);
        return;
    }
    if (rule->kind == TYPE_LIST) {
        if (type_list_accepts(rule, type)) return;
        error(site, "%s is not accepted by type list %s", type_string(type), rule->name->text);
    }
    Record *r = record(type);
    if (r && (r->capability || r->view_of)) error(site, "cannot inspect an opaque or borrowed value");
    if (rule->kind != STRUCTURAL && !declares_interface(r, rule))
        error(site, "%s must declare implements %s", type_string(type), rule->name->text);
    if (verified(rule, (Match){type, s->profile, s->context})) return;
    for (TypeMember *m = rule->members; m; m = m->next) {
        if (m->method) require_method(s, rule, m->signature, type, site);
        else require_field(rule, m->signature, type, site);
    }
}

void check_implementation(Program *p, Record *r) {
    Check check = {.program = p, .call_depth = -1};
    for (Implementation *i = r->implements; i; i = i->next)
        require_type(&check, i->rule, r->type, i->site);
}

void check_implementations(Program *p) {
    for (Module *m = p->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next)
            if (r->implements && !generic_record(r)) check_implementation(p, r);
    }
}

static unsigned declared_outcomes(Function *f) {
    unsigned declared = f->reason_mask;
    if ((f->outcomes & ERROR) && !(declared & ERROR_MASK)) declared |= ERROR_MASK;
    if ((f->outcomes & PANIC) && !(declared & PANIC_MASK)) declared |= PANIC_MASK;
    return declared;
}

static void validate_callable(TypeCheck *check) {
    Instance *i = check->method;
    Function *signature = check->signature, *f = i->function;
    const char *name = callable_name(f), *bound = check->rule->name->text;
    if (i->result != signature->result && !returns_function_value(i->result, signature->result))
        error(check->site, "%s returns %s but %s requires %s", name, type_string(i->result), bound,
              type_string(signature->result));
    if (f->result_access < signature->result_access)
        error(check->site, "%s weakens the result access required by %s", name, bound);
    for (int j = 0; i->text_access && j < signature->count; ++j)
        if (i->text_access[j] > signature->params[j].text_access)
            error(check->site, "%s requires stronger access to '%s' than %s permits", name,
                  f->params[j].name->text, bound);
    unsigned missing = (f->outcomes | i->outcomes) & ~signature->outcomes;
    if (missing)
        error(check->site, "%s can propagate an outcome that %s does not declare, add '%s' to its result", name,
              bound, missing & PANIC ? "panic" : missing & ERROR ? "err" : "?");
    unsigned typed = (signature->reason_mask & ERROR_MASK ? ERROR_MASK : 0) |
                     (signature->reason_mask & PANIC_MASK ? PANIC_MASK : 0);
    if ((i->reason_mask | declared_outcomes(f)) & typed & ~signature->reason_mask)
        error(check->site, "%s exceeds the failure types listed by %s", name, bound);
}

void validate_interfaces(Program *p) {
    for (TypeCheck *check = p->type_checks; check; check = check->next) {
        if (check->rule->kind == CALLABLE) {
            validate_callable(check);
            continue;
        }
        Instance *i = check->method;
        Function *sig = check->signature;
        const char *name = sig->name->text;
        const char *rule = check->rule->name->text;
        if (i->result != sig->result)
            error(check->site, "method '%s' returns %s but %s requires %s", name,
                  type_string(i->result), rule, type_string(sig->result));
        unsigned typed = (sig->reason_mask & ERROR_MASK ? ERROR_MASK : 0) |
                         (sig->reason_mask & PANIC_MASK ? PANIC_MASK : 0);
        Function *f = i->function;
        if (f->result_access < sig->result_access)
            error(check->site, "method '%s' weakens the result access required by %s", name, rule);
        if (i->text_access) {
            for (int j = 1; j < f->count; ++j) {
                Param formal = sig->params[j - !sig->receiver];
                if (i->text_access[j] > formal.text_access)
                    error(check->site, "method '%s' requires stronger access to '%s' than %s permits",
                          name, formal.name->text, rule);
            }
        }
        unsigned declared = declared_outcomes(f);
        if (((f->outcomes | i->outcomes) & ~sig->outcomes) ||
            ((i->reason_mask | declared) & typed & ~sig->reason_mask))
            error(check->site, "method '%s' exceeds the failure alternatives of %s", name, rule);
        if (sig->constraint && sig->constraint->effects) {
            unsigned forbidden = i->effects & ~sig->constraint->allowed;
            if (forbidden)
                error(check->site, "method '%s' exceeds %s with effect '%s'", name, rule,
                      effect_name((unsigned)__builtin_ctz(forbidden)));
        }
    }
}

static Type substitute(Token *site, Type variable, Type actual) {
    if (!actual) error(site, "cannot infer a generic argument");
    for (unsigned i = 0; i < list_depth(variable); ++i) actual = list_type(site, actual);
    return actual;
}

static Type argument_type(Instance *i, unsigned index) {
    Scheme *scheme = i->function->scheme;
    if (scheme->formals[index].dimension && i->sizes) return SIZE_ARGUMENT | i->sizes[index];
    int at = scheme->formals[index].anchor;
    if (at < 0) return i->callable_types ? i->callable_types[index] : UNKNOWN;
    Type actual = i->args[at];
    if (!at && generic_record(i->function->receiver)) {
        Record *receiver = record(actual);
        if (receiver && receiver->view_of) actual = receiver->view_of->type;
    }
    if (scheme->parameters[at].application)
        return pattern_argument(scheme->parameters[at].application, actual, index);
    return match_parameter(scheme->parameters[at].variable, actual);
}

Type *type_arguments(Instance *i) {
    Scheme *scheme = i->function->scheme;
    if (!scheme || !scheme->count) return NULL;
    if (is_constructor(i->function) && generic_record(i->function->receiver))
        return record(i->result)->application->arguments;
    Type *types = allocate(scheme->count * sizeof(Type));
    for (unsigned j = 0; j < scheme->count; ++j) types[j] = argument_type(i, j);
    return types;
}

Type generic_result(Instance *i) {
    Type type = i->function->scheme->result;
    return instantiate_type(i->function->name, type, (TypeBindings){i->function->scheme, type_arguments(i)});
}

Type concrete_type(Check *s, Token *t, Type type) {
    if (!open_type(type)) return type;
    Type actual = instantiate_type(t, type, s->bindings);
    if (!actual) error(t, "unbound generic type");
    return actual;
}

Type bound_type(Check *s, Token *name) {
    Scheme *scheme = s->bindings.scheme;
    if (scheme) {
        for (unsigned j = 0; j < scheme->count; ++j)
            if (is(name, scheme->formals[j].name->text)) return concrete_type(s, name, variable_type(j));
    }
    if (!s->module->type_rules) return UNKNOWN;
    NamedRule *entry = rule_position(s->module->type_rules, name);
    TypeRule *rule = entry->rule;
    if (!rule || rule->kind != TYPE_LIST || rule->count != 1) return UNKNOWN;
    if (entry->import) use_import(s, entry->import);
    return rule->types[0];
}

Type argument_context(Function *f, int index, Type *bindings, Node *expr) {
    Type declared = f->params[index].type;
    if (!declared && bindings && f->scheme->parameters[index].application) {
        Type pattern = f->scheme->parameters[index].application;
        Type concrete = instantiate_type(expr->token, pattern, (TypeBindings){f->scheme, bindings});
        Record *target = expr->kind == TUPLE && !concrete ? record(pattern) : NULL;
        return target && target->open_tuple ? pattern : concrete;
    }
    if (declared || !bindings ||
        !(literal(expr) || expr->kind == ARRAY || expr->kind == TUPLE || expr->kind == TABLE_LITERAL))
        return declared;
    Type variable = f->scheme->parameters[index].variable;
    if (!variable) return UNKNOWN;
    unsigned id = variable_index(variable);
    Type bound = bindings[id];
    if (bound & SIZE_ARGUMENT) error(expr->token, "a generic size cannot be used as a type");
    TypeRule *rule = f->scheme->formals[id].bound;
    if (!bound && rule && rule->kind == TYPE_LIST && rule->count == 1) bound = rule->types[0];
    return bound ? substitute(expr->token, variable, bound) : UNKNOWN;
}

bool callable_waits(Function *f, int index, Type actual, Type *bindings) {
    TypePattern param = f->scheme->parameters[index];
    if (param.variable || !param.rule || !param.rule->open) return false;
    Function *signature = param.rule->members->signature;
    TypeBindings outer = {f->scheme, bindings};
    for (int j = 0; j < signature->count; ++j)
        if (!instantiate_type(f->name, signature->params[j].type, outer) && !declared_argument(actual, j)) return true;
    return false;
}

void check_argument(Check *s, Function *f, int index, Type actual, Type *bindings, Token *site) {
    TypePattern param = f->scheme->parameters[index];
    if (param.application) {
        bind_pattern(s, site, (TypeBindings){f->scheme, bindings}, param.application, actual);
        return;
    }
    if (!param.variable && param.rule && param.rule->open) {
        require_open_callable(s, param.rule, actual, site, (TypeBindings){f->scheme, bindings});
        return;
    }
    if (!param.variable) {
        require_type(s, param.rule, actual, site);
        return;
    }
    unsigned id = variable_index(param.variable);
    Formal *formal = &f->scheme->formals[id];
    if (list_depth(param.variable) > list_depth(actual))
        error(site, "parameter '%s' requires a list with %u or more levels", f->params[index].name->text,
              list_depth(param.variable));
    actual = match_parameter(param.variable, actual);
    if (bindings[id]) {
        if (bindings[id] != actual)
            error(site, "generic '%s' requires the same type for every argument, got %s and %s",
                  formal->name->text, type_string(bindings[id]), type_string(actual));
        return;
    }
    require_type(s, formal->bound, actual, site);
    bindings[id] = actual;
}
