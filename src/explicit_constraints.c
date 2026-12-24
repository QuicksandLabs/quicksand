#include "explicit_data.h"
#include "context.h"
#include "generic.h"
#include "members.h"
#include <stdlib.h>

typedef struct {
    Token *name;
    const char *text;
    Type type;
    bool method;
} RequiredMember;

typedef struct Visit {
    Instance *instance;
    int index;
    struct Visit *next;
} Visit;

typedef struct {
    ExplicitScope *scope;
    Visit *seen;
    RequiredMember members[MAX_ARGS];
    unsigned count, work;
    Type concrete;
    bool incompatible;
} Requirements;

static bool refers(Node *n, Token *param) {
    return n && n->kind == IDENT && is(n->token, param->text);
}

static int passed_at(Node *call, Function *target, Token *param) {
    int index = instance_method(target);
    for (Node *arg = call->b; arg; arg = arg->next, ++index) {
        if (arg->a && arg->a->kind == SPREAD) return -1;
        if (!refers(arg->a, param)) continue;
        if (!arg->name) return index < target->count && !target->params[index].rest ? index : -1;
        for (int k = 0; k < target->count; ++k)
            if (!target->params[k].rest && is(arg->name, target->params[k].name->text)) return k;
    }
    return -1;
}

bool explicit_shared(ExplicitScope *scope, int left, int right) {
    Function *f = scope->function;
    Instance *i = f->specializations;
    if (!i) return false;
    for (QueryFact *fact = i->query_facts; fact; fact = fact->next) {
        if (fact->kind != Q_EXPRESSION) continue;
        Node *call = fact->expression;
        if (call->kind != CALL && call->kind != METHOD) continue;
        Instruction *op = explicit_call(scope, i, call);
        if (!op || !op->callee) continue;
        Function *target = op->callee->function;
        if (!target->scheme) continue;
        int a = passed_at(call, target, f->params[left].name), b = passed_at(call, target, f->params[right].name);
        if (a < 0 || b < 0) continue;
        TypePattern *p = target->scheme->parameters;
        if (p[a].variable && p[a].variable == p[b].variable) return true;
    }
    return false;
}

static void required_concrete(Requirements *requirements, Type type) {
    if (requirements->concrete && requirements->concrete != type) requirements->incompatible = true;
    requirements->concrete = type;
}

static void add(Requirements *requirements, RequiredMember member) {
    if (!member.text || !member.name || member.name->kind != NAME) {
        requirements->incompatible = true;
        return;
    }
    for (unsigned i = 0; i < requirements->count; ++i) {
        RequiredMember *previous = requirements->members + i;
        if (!is(member.name, previous->name->text)) continue;
        if (strcmp(previous->text, member.text)) requirements->incompatible = true;
        return;
    }
    if (requirements->count == MAX_ARGS) requirements->incompatible = true;
    else requirements->members[requirements->count++] = member;
}

static const char *signature(ExplicitScope *scope, Function *f, Instance *i) {
    Type result = i ? i->result : f->result;
    unsigned outcomes = f->outcomes | (i ? i->outcomes : 0);
    Failures failures = i ? instance_failures(i) : (Failures){f->reason_mask, f->outcome_row};
    for (unsigned family = ERROR; family <= PANIC; family *= 2)
        if ((f->outcomes & family) && !outcome_row_family_count(f->outcome_row, family))
            failures = without_family(failures, family);
    failures.reasons |= f->reason_mask;
    const char *shape = explicit_shape(scope, result, outcomes, failures);
    if (!shape || f->scheme || f->rest || f->keywords) return NULL;
    for (Node *clause = f->contracts; clause; clause = clause->next)
        if (is(clause->token, "requires")) return NULL;
    Buffer args = {0};
    for (int j = instance_method(f); j < f->count; ++j) {
        Param *p = f->params + j;
        if (p->shape) return NULL;
        const char *name = explicit_type(scope, i ? i->args[j] : p->type);
        if (!name) return NULL;
        const char *arg = format("%s%s%s %s", args.size ? ", " : "", p->copy ? "copy " : "", name, p->name->text);
        append(&args, arg, strlen(arg));
    }
    append(&args, "", 1);
    return format("%s %s(%s)", shape, f->name->text, args.data);
}

static void method(Requirements *requirements, Instance *instance, Node *call, Type receiver) {
    Instruction *op = explicit_call(requirements->scope, instance, call);
    if (!op || !op->callee) {
        if (is(call->name, "len") && sequence(receiver) && !(receiver & TAINT))
            add(requirements, (RequiredMember){call->name, "int len()", I32, true});
        return;
    }
    for (size_t j = 0; j < target_count(op); ++j) {
        Instance *target = target_at(op, j);
        if (!target->function->receiver) continue;
        const char *text = signature(requirements->scope, target->function, target);
        add(requirements, (RequiredMember){call->name, text, target->result, true});
    }
}

static void field(Requirements *requirements, Node *access, Type receiver) {
    Record *r = record(receiver);
    if (!r || r->capability || r->view_of || r->tuple || vector_type(receiver)) return;
    for (int i = 0; i < r->count; ++i) {
        Field *member = r->fields + i;
        if (!member->name || !is(access->name, member->name->text)) continue;
        const char *type = explicit_type(requirements->scope, member->type);
        const char *text = type ? format("%s %s", type, member->name->text) : NULL;
        add(requirements, (RequiredMember){access->name, text, member->type, false});
        return;
    }
}

static void collect(Requirements *requirements, Instance *instance, int index, unsigned depth) {
    if (depth > MAX_DEPTH || requirements->incompatible) return;
    for (Visit *visit = requirements->seen; visit; visit = visit->next)
        if (visit->instance == instance && visit->index == index) return;
    Visit *visit = allocate(sizeof(Visit));
    *visit = (Visit){instance, index, requirements->seen};
    requirements->seen = visit;
    Token *param = instance->function->params[index].name;
    Type type = instance->args[index];
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next) {
        if (++requirements->work > 1000000) error(param, "inferred constraint exceeds analysis limit");
        if (fact->kind != Q_EXPRESSION) continue;
        Node *n = fact->expression;
        if ((n->kind == FIELD || n->kind == METHOD) && refers(n->a, param)) {
            if (n->kind == FIELD) field(requirements, n, type);
            else method(requirements, instance, n, type);
        }
        if ((n->kind == BINARY || n->kind == UNARY || n->kind == INDEX) &&
            (refers(n->a, param) || refers(n->b, param)) && (integer(type) || floating(type) || type == BOOL))
            required_concrete(requirements, type);
        if (n->kind != CALL && n->kind != METHOD) continue;
        bool passes = false;
        for (Node *arg = n->b; arg; arg = arg->next) passes |= refers(arg->a, param);
        if (!passes) continue;
        Instruction *op = explicit_call(requirements->scope, instance, n);
        if (!op) continue;
        for (size_t j = 0; j < target_count(op); ++j) {
            Instance *target = target_at(op, j);
            Function *f = target->function;
            int k = passed_at(n, f, param);
            if (k < 0) continue;
            if (f->params[k].type && f->params[k].type == type) required_concrete(requirements, type);
            else if (target->args[k] == type) collect(requirements, target, k, depth + 1);
        }
    }
}

static bool equivalent(Requirements *requirements, TypeRule *rule) {
    if (!rule || rule->kind != STRUCTURAL || rule->count != requirements->count) return false;
    for (TypeMember *member = rule->members; member; member = member->next) {
        Function *f = member->signature;
        if (f->constraint && f->constraint->effects) return false;
        bool found = false;
        for (unsigned i = 0; i < requirements->count; ++i) {
            RequiredMember *required = requirements->members + i;
            if (required->method != member->method || !is(f->name, required->name->text)) continue;
            if (f->result != required->type) return false;
            if (member->method) {
                const char *text = signature(requirements->scope, f, NULL);
                if (!text || strcmp(text, required->text)) return false;
            }
            found = true;
            break;
        }
        if (!found) return false;
    }
    return true;
}

static const char *existing(Requirements *requirements) {
    Module *module = requirements->scope->function->module;
    if (!module->type_rules) return NULL;
    const char *match = NULL;
    for (size_t i = 1; i < module->tokens.count; ++i) {
        Token *token = module->tokens.data + i;
        if (!is(token - 1, "interface") || token->kind != NAME) continue;
        if (!equivalent(requirements, find_type_rule(module, token))) continue;
        if (match) return NULL;
        match = token->text;
    }
    return match;
}

static int compare_members(const void *a, const void *b) {
    return strcmp(((const RequiredMember *)a)->name->text, ((const RequiredMember *)b)->name->text);
}

const char *explicit_requirement(ExplicitScope *scope, int index) {
    Requirements requirements = {.scope = scope};
    Instance *head = scope->function->specializations;
    if (head && head->text_access && head->text_access[index]) required_concrete(&requirements, head->args[index]);
    for (Instance *i = head; i; i = i->sibling) collect(&requirements, i, index, 0);
    if (requirements.incompatible) return NULL;
    if (requirements.concrete) {
        for (Instance *i = head; i; i = i->sibling)
            if (i->args[index] != requirements.concrete) return NULL;
        return explicit_type(scope, requirements.concrete);
    }
    if (!requirements.count) return NULL;
    const char *name = existing(&requirements);
    if (name) return name;
    qsort(requirements.members, requirements.count, sizeof(RequiredMember), compare_members);
    Buffer fields = {0};
    for (unsigned j = 0; j < requirements.count; ++j) {
        if (j) append(&fields, ", ", 2);
        const char *text = requirements.members[j].text;
        append(&fields, text, strlen(text));
    }
    append(&fields, "", 1);
    return format("{ %s }", fields.data);
}
