#include "explicit_data.h"
#include "build_diff_data.h"
#include "check.h"
#include "failure_names.h"
#include "context.h"
#include "generic.h"
#include "members.h"
#include "type_labels.h"
#include <stdlib.h>

typedef struct {
    Token *site;
    const char *value, *label;
    unsigned level;
} Decision;

typedef struct {
    ExplicitScope *scope;
    Instance *instance;
    Decision *items;
    const char *label;
    size_t count, capacity;
} Decisions;

static const char *context_site(void *data, Binding *binding, Token *token) {
    ExplicitProject *project = data;
    const char *path = binding && binding->source ? binding->source->source.path : token->source->path;
    for (size_t i = 0; i < project->count; ++i) {
        ExplicitFile *file = project->files + i;
        if (!file->module || strcmp(file->path, path)) continue;
        if (binding && binding->source) return file->name;
        Tokens tokens = file->module->tokens;
        size_t lo = 0, hi = tokens.count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (tokens.data[mid].start < token->start) lo = mid + 1;
            else hi = mid;
        }
        return format("%s@%s#%zu", token->text, file->name, lo + 1);
    }
    const char *base = strrchr(path, '/');
    return format("%s@%s", token->text, base ? base + 1 : path);
}

static const char *instance_label(ExplicitScope *scope, Instance *instance, bool context) {
    Function *f = instance->function;
    const char *receiver = f->receiver ? format("%s.", f->receiver->name->text) : "";
    if (generic_record(f->receiver)) {
        Type concrete = is_constructor(f) ? instance->result : instance->args[0];
        receiver = format("%s.", type_string(concrete));
    }
    Buffer args = {0};
    for (int j = instance_method(f); j < f->count; ++j) {
        const char *type = parameter_label(f, instance, j, false);
        if (args.size) append(&args, ", ", 2);
        append(&args, type, strlen(type));
    }
    append(&args, "", 1);
    const char *key = context ? context_label(instance, context_site, scope->project) : "";
    return format("%s%s%s(%s)%s%s", receiver, f->name->text, member_suffix(f), args.data, *key ? " with " : "", key);
}

static void note(Decisions *decisions, Token *site, unsigned level, const char *text) {
    if (!site || !text || decisions->scope->level < level || !*text ||
        site->source != &decisions->scope->file->module->source) return;
    if (decisions->count == MAX_TOKENS) fatal("too many explicit decisions");
    if (decisions->count == decisions->capacity) {
        size_t bytes = decisions->count * sizeof(Decision);
        decisions->capacity = decisions->count ? decisions->count * 2 : 64;
        decisions->items = resize_array(decisions->items, bytes, bytes, decisions->capacity * sizeof(Decision));
    }
    decisions->items[decisions->count++] = (Decision){site, text, decisions->label, level};
}

static int by_fact(const void *left, const void *right) {
    const Decision *a = left, *b = right;
    if (a->site->start != b->site->start) return a->site->start > b->site->start ? 1 : -1;
    if (a->level != b->level) return a->level > b->level ? 1 : -1;
    return strcmp(a->value, b->value);
}

static int by_instance(const void *left, const void *right) {
    int comparison = by_fact(left, right);
    if (comparison) return comparison;
    return strcmp(((const Decision *)left)->label, ((const Decision *)right)->label);
}

static void contribute(Decisions *decisions, unsigned instances) {
    if (!decisions->count) return;
    Decision *items = decisions->items;
    qsort(items, decisions->count, sizeof(Decision), by_instance);
    for (size_t i = 0, end; i < decisions->count; i = end) {
        Decision *decision = items + i;
        unsigned count = 1;
        for (end = i + 1; end < decisions->count && !by_fact(decision, items + end); ++end)
            if (strcmp(items[end].label, items[end - 1].label)) ++count;
        if (count == instances) explicit_note(decisions->scope->file, decision->site, decision->level, decision->value);
        else {
            for (size_t j = i; j < end; ++j) {
                if (j > i && !strcmp(items[j - 1].label, items[j].label)) continue;
                explicit_note(decisions->scope->file, decision->site, decision->level,
                              format("%s in %s", decision->value, items[j].label));
            }
        }
    }
}

static const char *split_failures(Instance *i, Instruction *op, bool escaping) {
    Failures all = operation_failures(op), part = {.reasons = all.reasons & (escaping ? ~op->handled : op->handled)};
    for (size_t j = 0; j < all.types.count; ++j)
        if (failure_escapes(i, op, all.types.items[j]) == escaping)
            add_failure_type(&part, all.types.items[j]);
    return listed_failures(part);
}

static bool parameter(Function *function, Token *site) {
    for (int j = 0; j < function->count; ++j)
        if (function->params[j].name == site) return true;
    return false;
}

static void defaults(Decisions *decisions, Node *call) {
    Instruction *op = explicit_call(decisions->scope, decisions->instance, call);
    if (!op || !op->callee) return;
    Function *f = op->callee->function;
    if (!f->count || !f->params[f->count - 1].value) return;
    bool passed[MAX_ARGS] = {0};
    int j = instance_method(f);
    for (Node *arg = call->b; arg && j < f->count; arg = arg->next, ++j) {
        if (!arg->name) passed[j] = true;
        else for (int k = 0; k < f->count; ++k) passed[k] |= is(arg->name, f->params[k].name->text);
    }
    for (int k = 0; k < f->count; ++k)
        if (!passed[k] && f->params[k].value)
            note(decisions, call->token, 2, format("selected default %s.%s", f->name->text, f->params[k].name->text));
}

static void events(Decisions *decisions) {
    ExplicitScope *scope = decisions->scope;
    Function *f = scope->function;
    for (QueryFact *fact = decisions->instance->query_facts; fact; fact = fact->next) {
        Token *site = fact->site;
        if (fact->kind == Q_REFERENCE && fact->declaration == site && !parameter(f, site)) {
            ExplicitBinding *binding = explicit_binding(scope, site);
            if (!binding) continue;
            Node *assignment = binding->assignment;
            if (!assignment || !assignment->type)
                note(decisions, site, 1, format("%s has type %s", site->text, type_string(fact->type)));
            if (scope->level >= 2 && assignment && !assignment->mode)
                note(decisions, site, 2, format("%s binding %s", binding->changed ? "mut" : "let", site->text));
        }
        if (scope->level >= 4 && (fact->kind == Q_MUTATE || fact->kind == Q_MOVE || fact->kind == Q_WRITE)) {
            int slot = fact->flow.to;
            Instance *instance = decisions->instance;
            if (slot > 0 && slot < instance->slots) {
                Storage *storage = instance->storage + slot;
                const char *location = storage->reg == IMMEDIATE ? "immediate" : storage->reg ? "register" :
                                       storage->vector_reg ? "vector register" : format("frame offset %u", storage->offset);
                const char *action = fact->kind == Q_MOVE ? "move" : fact->kind == Q_MUTATE ? "mutate" : "store";
                note(decisions, site, 4, format("%s slot %d in %s", action, slot, location));
            }
        }
        if (fact->kind != Q_EXPRESSION) continue;
        Node *expression = fact->expression;
        if (expression->kind == LITERAL && fact->type && fact->type != NEVER &&
            fact->type != I32 && fact->type != STR && fact->type != BOOL && fact->type != F64)
            note(decisions, site, 1, format("literal has type %s", type_string(fact->type)));
        if (scope->level >= 2 && (expression->kind == CALL || expression->kind == METHOD))
            defaults(decisions, expression);
    }
}

static void instruction(Decisions *decisions, Instruction *op) {
    unsigned level = decisions->scope->level;
    Token *site = op->token;
    if (level == 5) {
        if (op->discharged)
            note(decisions, site, 5, format("eliminated check for %s by range analysis", listed_failures((Failures){.reasons = op->discharged})));
        if (op->reasons)
            note(decisions, site, 5, format("%s check for %s", op->inactive ? "inactive" : "retained",
                                           listed_failures(operation_failures(op))));
    }
    if (op->inactive) return;
    if (op->op == INVOKE) {
        if (op->dispatch && op->dispatch->base && op->dispatch->base->interface &&
            op->dispatch->base->interface->kind == CALLABLE)
            note(decisions, site, 2, format("%s value selects its target at run time", op->dispatch->base->name->text));
        else if (op->dispatch && op->dispatch->base)
            note(decisions, site, 2, format("dyn %s selects slot %u for %s", op->dispatch->base->name->text,
                                           op->dispatch->index, op->dispatch->contract->name->text));
        for (size_t i = 0; i < target_count(op); ++i)
            note(decisions, site, 2,
                 format("resolved call %s", instance_label(decisions->scope, target_at(op, i), level >= 3)));
    }
    if (op->op == BORROW_VIEW && op->contract)
        note(decisions, site, 2, format("forms %s%s from %s", op->contract->interface &&
                                        op->contract->interface->kind == CALLABLE ? "" : "dyn ",
                                        op->contract->name->text, type_string((Type)op->imm)));
    if (op->op == CONVERT)
        note(decisions, site, 2, format("conversion %s to %s", type_string(op->imm & 255), type_string(op->imm >> 8)));
    if (op->op == TRANSCODE)
        note(decisions, site, 2, format("transcode to %s", type_string((Type)op->imm)));
    if (level < 3) return;
    const char *handled = split_failures(decisions->instance, op, false);
    const char *escaping = split_failures(decisions->instance, op, true);
    if (*handled) note(decisions, site, 3, format("handles %s", handled));
    if (*escaping) note(decisions, site, 3, format("propagates %s", escaping));
    if (level < 4) return;
    const char *operation = NULL;
    switch (op->op) {
    case CLONE: operation = "copy into independent storage"; break;
    case COPY: operation = "copy value"; break;
    case MOVE_BINDING: case CONSUME: operation = "move ownership"; break;
    case KEEP_ALIVE: operation = "keep borrowed value alive through call"; break;
    case OPEN_VIEW: case BORROW_VIEW: operation = "borrow dynamic view"; break;
    case VIEW: operation = op->slice_plan == SLICE_COPY || op->row_slice_plan == SLICE_COPY ?
                           "copy into independent sequence snapshot" : "borrow sequence view"; break;
    case ACQUIRE: operation = "acquire linear resource"; break;
    case ENTER_SCOPE: operation = "enter resource scope"; break;
    case EXIT_SCOPE: operation = "leave resource scope"; break;
    case NEW_LIST: operation = "allocate list storage"; break;
    case TEXT_JOIN: operation = op->imm & GROW_TEXT ? "grow text storage" : "join text parts"; break;
    case TEXT_FORMAT: operation = op->imm >> 16 ? "fixed formatting buffer" : "variable formatting buffer"; break;
    case END_BINDING: operation = "end binding lifetime"; break;
    default: break;
    }
    note(decisions, site, 4, operation);
}

static void instance_facts(Decisions *decisions) {
    ExplicitScope *scope = decisions->scope;
    Instance *i = decisions->instance;
    Function *f = i->function;
    Token *site = f->implicit ? f->start : f->name;
    if (!explicit_result(f) && !f->test && !f->implicit) {
        const char *shape = explicit_shape(scope, i->observed_text_result ? i->observed_text_result : i->result, i->outcomes, instance_failures(i));
        note(decisions, site, 1, format("%s returns %s", f->name->text, shape ? shape : type_string(i->observed_text_result ? i->observed_text_result : i->result)));
    }
    for (int j = instance_method(f); j < f->count; ++j) {
        Param *parameter = f->params + j;
        TypePattern pattern = f->scheme ? f->scheme->parameters[j] : (TypePattern){0};
        if (parameter->rest) {
            const char *kind = parameter->rest == KEYWORD_REST ? "keyword" : "positional";
            note(decisions, parameter->name, 1, format("%s rest parameter %s has type %s",
                 kind, parameter->name->text, type_string(i->args[j])));
        } else if (!parameter->type && !pattern.rule && !pattern.variable && !pattern.application)
            note(decisions, parameter->name, 1,
                 format("open parameter %s inferred as %s", parameter->name->text,
                        access_type(i->args[j], i->text_access ? i->text_access[j] : TEXT_READ)));
        if (scope->level >= 2 && pattern.variable) {
            const char *variable = f->scheme->formals[variable_index(pattern.variable)].name->text;
            Type actual = match_parameter(pattern.variable, i->args[j]);
            note(decisions, parameter->name, 2, format("%s resolves to %s", variable, type_string(actual)));
        }
        if (scope->level >= 2 && (parameter->shape & SHAPE_VARIABLE)) {
            const char *dimension = f->scheme->formals[parameter->shape & ~SHAPE_VARIABLE].name->text;
            note(decisions, parameter->name, 2, format("%s resolves to %u", dimension, parameter_shape(i, j)));
        }
        if (scope->level >= 4) {
            Record *r = record(i->args[j]);
            const char *passing = parameter->copy ? "explicit copy" : r && r->view_of ? "borrowed view" :
                                  linear(i->args[j]) ? "linear transfer" : "by value";
            note(decisions, parameter->name, 4, format("pass %s %s", parameter->name->text, passing));
        }
    }
    if (scope->level >= 3) {
        const char *key = context_label(i, context_site, scope->project);
        if (*key) explicit_note(scope->file, site, 3, format("%s context %s", f->name->text, key));
        if (!f->constraint || !f->constraint->effects || i->effects != f->constraint->allowed)
            note(decisions, site, 3, format("%s inferred %s", f->name->text, explicit_effects(i->effects)));
        if (i->reason_mask) note(decisions, site, 3, format("%s alternatives %s", f->name->text, listed_failures(instance_failures(i))));
    }
    if (scope->level >= 4) {
        if (i->allocation) note(decisions, i->allocation, 4, "allocation possible");
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup)
                note(decisions, r->name, 4, format("cleanup by %s", instance_label(scope, r->cleanup, true)));
    }
    if (scope->level == 5) {
        const char *bound = i->stack_bound == SIZE_MAX ? "unknown" : format("%zu bytes", i->stack_bound);
        explicit_note(scope->file, site, 5,
                      format("instance %s returns %s", decisions->label, access_type(i->observed_text_result ? i->observed_text_result : i->result, f->result_access)));
        note(decisions, site, 5, format("frame %u bytes, stack bound %s", frame_size(i), bound));
    }
    events(decisions);
    if (scope->level >= 2)
        for (Instruction *op = i->first; op; op = op->next) instruction(decisions, op);
}

void explicit_facts(ExplicitScope *scope) {
    Function *f = scope->function;
    if (!f->specializations) {
        explicit_note(scope->file, f->name, 1, format("%s unresolved without a selected instance", f->name->text));
        return;
    }
    Decisions decisions = {.scope = scope};
    unsigned instances = 0;
    for (Instance *i = f->specializations; i; i = i->sibling) {
        ++instances;
        decisions.instance = i;
        decisions.label = instance_label(scope, i, true);
        instance_facts(&decisions);
    }
    contribute(&decisions, instances);
}

static Token *at_position(Tokens tokens, unsigned line, unsigned column) {
    size_t lo = 0, hi = tokens.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        Token *t = tokens.data + mid;
        if (t->line < line || (t->line == line && t->column < column)) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= tokens.count) return NULL;
    Token *t = tokens.data + lo;
    return t->line == line && t->column == column ? t : NULL;
}

static bool report_decision(const char *field) {
    static const char *const keys[] = {
        "layout", "copy threshold", "field ", "tag", "linear duty", "loop bound", "precheck ", "dispatch ",
        "targets", "heap ceiling", "stack ceiling", "recursion ceiling", "branch ", "CPU test", "lowering ",
        "indexed load", "indexed store", "append ", "sequence ", "entry variant", "database route", "exported"
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i)
        if (!strncmp(field, keys[i], strlen(keys[i]))) return true;
    return false;
}

void explicit_build_facts(ExplicitProject *project, Program *program) {
    build_capture(program, (Buffer){0}, (Buffer){0}, false);
    BuildReport report = {0};
    if (!read_build_report(program->build_record, &report) || report.full)
        fatal("cannot read complete build decisions");
    const char *root = program->root->source.path, *slash = strrchr(root, '/');
    size_t prefix = slash ? (size_t)(slash + 1 - root) : 0;
    for (size_t i = 0; i < project->count; ++i) {
        ExplicitFile *file = project->files + i;
        if (!file->selected) continue;
        Tokens tokens = file->module->tokens;
        if (tokens.count < 2) continue;
        explicit_note(file, tokens.data, 5, format("unverified build for %s, CPU %s, proof budget %u, Quartz budget %u",
                                                 target_label(program), machine_name(program->model),
                                                 program->proof_budget, program->written_budget));
        const char *path = strncmp(file->path, root, prefix) ? file->path : file->path + prefix;
        for (unsigned j = 0; j < report.count; ++j) {
            BuildFact *fact = report.facts + j;
            if (!fact->line || strcmp(fact->file, path) || !report_decision(fact->field)) continue;
            Token *site = at_position(tokens, fact->line, fact->column);
            if (site) explicit_note(file, site, 5, format("%s %s %s", fact->subject, fact->field, fact->value));
        }
    }
}
