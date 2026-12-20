#include "explicit_data.h"
#include "check.h"
#include "context.h"
#include "effects.h"
#include "generic.h"
#include "incremental.h"

static size_t token_index(ExplicitScope *scope, Token *token) {
    Tokens tokens = scope->file->module->tokens;
    uintptr_t delta = (uintptr_t)token - (uintptr_t)tokens.data;
    if (delta >= tokens.count * sizeof(Token) || delta % sizeof(Token)) return SIZE_MAX;
    return delta / sizeof(Token);
}

ExplicitBinding *explicit_binding(ExplicitScope *scope, Token *token) {
    size_t index = token_index(scope, token);
    return index == SIZE_MAX ? NULL : scope->bindings + index;
}

static Instruction **call_slot(ExplicitCalls *map, Token *site) {
    unsigned mask = map->capacity - 1;
    unsigned at = ((unsigned)((uintptr_t)site >> 3) * 2654435761u) & mask;
    while (map->slots[at] && map->slots[at]->token != site) at = (at + 1) & mask;
    return map->slots + at;
}

Instruction *explicit_call(ExplicitScope *scope, Instance *instance, Node *call) {
    ExplicitCalls *map = scope->project->calls + instance->ordinal;
    if (!map->capacity) {
        unsigned count = 0;
        for (Instruction *op = instance->first; op; op = op->next) count += op->op == INVOKE;
        for (map->capacity = 4; map->capacity < 2 * count; map->capacity *= 2) {}
        map->slots = allocate(map->capacity * sizeof(Instruction *));
        for (Instruction *op = instance->first; op; op = op->next)
            if (op->op == INVOKE) *call_slot(map, op->token) = op;
    }
    return *call_slot(map, call->token);
}

const char *explicit_type(ExplicitScope *scope, Type type) {
    if (!type || type == NEVER || type == UNION_SLOT || (type & TYPE_VARIABLE)) return NULL;
    if (type & TAINT) {
        const char *name = explicit_type(scope, unqualified(type));
        return name ? format("tainted %s", name) : NULL;
    }
    if (type & LIST) {
        const char *name = explicit_type(scope, element(type));
        return name ? format("list(%s)", name) : NULL;
    }
    Record *r = record(type);
    if (!r || vector_type(type)) return type_string(type);
    if (r->view_of) {
        Record *base = r->view_of;
        Module *module = scope->function->module;
        bool visible = base->interface ? find_type_rule(module, base->name) == base->interface :
                                         find_record(module, base->name) == base;
        return visible ? type_string(type) : NULL;
    }
    if (r->capability) return NULL;
    if (r->tuple) {
        for (int j = 0; j < r->count; ++j)
            if (!explicit_type(scope, r->fields[j].type)) return NULL;
        return record_name(r);
    }
    if (!r->module || find_record(scope->function->module, r->name) != r) return NULL;
    return type_string(type);
}

static const char *alternatives(unsigned reasons) {
    Buffer b = {0};
    for (Reason code = P_OVERFLOW; code < R_ABSENT; ++code) {
        if (!(reasons & (1u << code))) continue;
        const char *name = reason_name(code);
        if (b.size) append(&b, " | ", 3);
        append(&b, name, strlen(name));
    }
    append(&b, "", 1);
    return (const char *)b.data;
}

const char *explicit_shape(ExplicitScope *scope, Type type, unsigned outcomes, unsigned reasons) {
    const char *result = explicit_type(scope, type);
    if (!result) return NULL;
    if (outcomes & NONE) result = format("%s?", result);
    for (unsigned tag = ERROR; tag <= PANIC; tag <<= 1) {
        if (!(outcomes & tag)) continue;
        const char *family = tag == ERROR ? "err" : "panic";
        unsigned subset = reasons & family_mask(tag);
        if (scope->level >= 3 && subset) result = format("%s %s(%s)", result, family, alternatives(subset));
        else result = format("%s %s", result, family);
    }
    return result;
}

const char *explicit_effects(unsigned effects) {
    if (!effects) return "pure";
    Buffer b = {0};
    for (unsigned j = 0; j < EFFECT_COUNT; ++j) {
        if (!(effects & (1u << j))) continue;
        if (b.size) append(&b, ", ", 2);
        const char *name = effect_name(j);
        append(&b, name, strlen(name));
    }
    append(&b, "", 1);
    return format("effects(%s)", b.data);
}

static void references(ExplicitScope *scope, Instance *instance) {
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next) {
        if (fact->kind != Q_REFERENCE) continue;
        ExplicitBinding *binding = explicit_binding(scope, fact->site);
        if (!binding) continue;
        if (binding->type && binding->type != fact->type) binding->mixed = true;
        if (binding->declaration && binding->declaration != fact->declaration) binding->mixed = true;
        binding->type = fact->type;
        binding->declaration = fact->declaration;
        binding->bound |= fact->site == fact->declaration;
    }
    unsigned count = 0;
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next)
        if ((fact->kind == Q_WRITE || fact->kind == Q_MUTATE) && (unsigned)fact->flow.to < MAX_SLOTS &&
            (unsigned)fact->flow.to >= count) count = (unsigned)fact->flow.to + 1;
    ExplicitBinding **slots = allocate(count * sizeof(ExplicitBinding *));
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next) {
        if (fact->kind != Q_WRITE || (unsigned)fact->flow.to >= count) continue;
        ExplicitBinding *binding = explicit_binding(scope, fact->site);
        if (binding && binding->bound) slots[fact->flow.to] = binding;
    }
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next) {
        if (fact->kind != Q_WRITE && fact->kind != Q_MUTATE) continue;
        if ((unsigned)fact->flow.to >= count) continue;
        ExplicitBinding *binding = explicit_binding(scope, fact->site);
        if (binding && binding->bound && fact->kind == Q_WRITE) continue;
        if (slots[fact->flow.to]) slots[fact->flow.to]->changed = true;
        else if (binding && binding->declaration) {
            ExplicitBinding *decl = explicit_binding(scope, binding->declaration);
            if (decl) decl->changed = true;
        }
    }
}

static Token *declaration_start(ExplicitScope *scope, Node *n, Token *name) {
    if (!n->type) return n->bound ? NULL : name;
    Tokens tokens = scope->file->module->tokens;
    size_t k = token_index(scope, name);
    if (!k || k == SIZE_MAX) return NULL;
    size_t start = k - 1;
    if (n->bound && is(tokens.data + start, "]")) {
        size_t depth = 1;
        while (start && depth) {
            Token *t = tokens.data + --start;
            if (is(t, "[")) --depth;
            else if (is(t, "]")) ++depth;
        }
        if (depth || !start) return NULL;
        --start;
    }
    if (is(tokens.data + start, ")")) {
        size_t depth = 1;
        while (start && depth) {
            Token *t = tokens.data + --start;
            if (is(t, "(")) --depth;
            else if (is(t, ")")) ++depth;
        }
        if (depth) return NULL;
        if (start && (is(tokens.data + start - 1, "list") || is(tokens.data + start - 1, "mutable") ||
                      is(tokens.data + start - 1, "growable"))) --start;
    }
    while (start) {
        Token *t = tokens.data + start - 1;
        if (!(is(t, "wrap") || is(t, "dyn") || is(t, "tainted") || is(t, "unsigned") || is(t, "signed") ||
              is(t, "long") || is(t, "short"))) break;
        --start;
    }
    return tokens.data + start;
}

static bool tuple_bindings(ExplicitScope *scope, Node *n, bool emit) {
    bool new_name = false, existing = false, changed = false, fixed = false;
    Token *first = n->a->token;
    for (Node *a = n->a->a; a; a = a->next) {
        if (!a->a || a->a->kind != IDENT || is(a->a->token, "_")) return false;
        Token *name = a->a->token;
        ExplicitBinding *binding = explicit_binding(scope, name);
        if (!binding || !binding->bound) {
            existing = true;
            continue;
        }
        binding->assignment = n;
        new_name = true;
        changed |= binding->changed;
        fixed |= !binding->changed;
    }
    if (!new_name) return true;
    if (existing || (changed && fixed)) return false;
    size_t index = token_index(scope, first);
    if (index == SIZE_MAX) return false;
    if (index && is(first - 1, "(")) --first;
    if (emit) explicit_insert(scope->file, first->start, 0, changed ? "mut " : "let ");
    return true;
}

static void walk(ExplicitScope *scope, Node *node, unsigned depth, bool emit) {
    if (depth > 4 * MAX_DEPTH) fatal("declaration nesting too deep");
    for (Node *n = node; n; n = n->next) {
        if (n->kind == ASSIGN && n->a->kind == IDENT) {
            Token *name = n->a->token;
            ExplicitBinding *binding = explicit_binding(scope, name);
            if (binding && binding->bound) {
                binding->assignment = n;
                Token *start = declaration_start(scope, n, name);
                if (!start) scope->writable = false;
                if (emit) {
                    if (!n->mode && scope->writable)
                        explicit_insert(scope->file, start->start, 0, binding->changed ? "mut " : "let ");
                    const char *type = binding->mixed ? NULL : explicit_type(scope, binding->type);
                    if (type && string(binding->type) && !n->type && n->mode != 1 && n->mode != 3 && !constant_name(name))
                        type = access_type(binding->type, TEXT_GROW);
                    if (type && !n->type && !n->bound && !scope->open &&
                        (!record(binding->type) || !record(binding->type)->tuple))
                        explicit_insert(scope->file, name->start, 1, format("%s ", type));
                }
            }
        } else if (n->kind == ASSIGN && n->a->kind == TUPLE && !n->mode) {
            if (!tuple_bindings(scope, n, emit && scope->writable)) scope->writable = false;
        }
        Node *children[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        for (size_t j = 0; j < sizeof(children) / sizeof(*children); ++j)
            if (children[j]) walk(scope, children[j], depth + 1, emit);
    }
}

static void header(ExplicitScope *scope) {
    Function *f = scope->function;
    if (f->implicit || f->test || f->transaction || f->member) return;
    explicit_parameters(scope);
    if (f->scheme) scope->open = true;
    if (scope->notes || scope->open || !f->specializations || scope->project->minimal) return;
    Type type = f->specializations->result;
    unsigned effects = f->specializations->effects, outcomes = f->specializations->outcomes;
    unsigned reasons = f->specializations->reason_mask;
    bool same_effects = !*context_key(f->specializations), same_result = true;
    for (Instance *i = f->specializations->sibling; i; i = i->sibling) {
        same_effects &= effects == i->effects && !*context_key(i);
        same_result &= type == i->result && outcomes == i->outcomes;
        if (scope->level >= 3) same_result &= reasons == i->reason_mask;
    }
    bool result = explicit_result(f);
    if (same_result && !result) {
        const char *shape = explicit_shape(scope, type, outcomes, reasons);
        if (shape) explicit_insert(scope->file, f->name->start, 2, format("%s ", shape));
    }
    if (same_effects && scope->level >= 3 && (!f->constraint || !f->constraint->effects)) {
        Token *site = f->start;
        if (is(site, "generic")) {
            while (++site < f->name && !site->newline) {}
        }
        explicit_insert(scope->file, site->start, 1, format("%s ", explicit_effects(effects)));
    }
}

void explicit_edits(ExplicitProject *project, Program *program, bool notes) {
    project->calls = allocate((size_t)program->instance_count * sizeof(ExplicitCalls));
    if (notes && project->options.level == 5) explicit_build_facts(project, program);
    for (size_t i = 0; i < project->count; ++i) {
        ExplicitFile *file = project->files + i;
        if (!file->selected) continue;
        Module *m = file->module;
        ExplicitBinding *bindings = allocate(m->tokens.count * sizeof(ExplicitBinding));
        for (Function *f = m->functions; f; f = f->next) {
            ExplicitScope scope = {
                .project = project, .file = file, .function = f, .bindings = bindings,
                .notes = notes,
                .writable = project->options.level >= 2 &&
                            (!project->omit_bindings || (project->conflicts && f->ordinal < project->check_count &&
                                                        !project->conflicts[f->ordinal])),
                .level = project->options.level
            };
            for (Instance *instance = f->specializations; instance; instance = instance->sibling)
                references(&scope, instance);
            header(&scope);
            walk(&scope, f->body, 0, false);
            if (notes) explicit_facts(&scope);
            else if (f->specializations && !project->minimal) walk(&scope, f->body, 0, true);
        }
    }
}
