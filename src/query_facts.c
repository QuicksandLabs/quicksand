#include "query_facts.h"
#include "quartz.h"
#include "effects.h"
#include "failure_names.h"
#include "notebook.h"
#include "coverage_data.h"
#include "coverage_samples.h"
#include "trial.h"
#include "sim_settings.h"
#include "type_labels.h"

static QValue owner_cell(Function *f) {
    if (f->implicit) return q_null();
    NotebookCell *cell = notebook_cell(f->name->source, f->name->start);
    return q_text(cell ? cell->name : NULL);
}

static const char *access_text(Type type, unsigned access) {
    return type == UNION_SLOT ? "union payload" : access_type(type, access);
}

static const char *type_text(Type type) {
    return access_text(type, TEXT_READ);
}

static const char *expression_kind(Kind kind) {
    static const char *const names[] = {
        [LITERAL] = "literal", [IDENT] = "identifier", [UNARY] = "unary", [BINARY] = "binary",
        [SPREAD] = "spread", [ADDRESS_OF] = "address", [DEREFERENCE] = "dereference", [NEW_NODE] = "new",
        [CHAIN] = "comparison", [CALL] = "call", [METHOD] = "method", [INDEX] = "index",
        [SLICE] = "slice", [CONDITIONAL] = "conditional", [COALESCE] = "coalesce",
        [ARRAY] = "array", [TABLE_LITERAL] = "table", [INTERPOLATE] = "interpolation", [CAST] = "cast", [RANGE] = "range",
        [COMPREHENSION] = "comprehension", [MATCH] = "match", [QUANTIFIER] = "quantifier",
        [TUPLE] = "tuple", [FIELD] = "field", [MEASURE] = "measure", [DESTRUCT] = "destruct",
        [COMPTIME] = "comptime", [CPU_DISPATCH] = "dispatch", [ISEL] = "isel", [HOIST] = "hoist"
    };
    return (size_t)kind < sizeof(names) / sizeof(*names) && names[kind] ? names[kind] : "expression";
}

QList *q_parameter_types(Function *f, Instance *inst) {
    QList *types = q_array((unsigned)f->count);
    for (int i = 0; i < f->count; ++i) types->items[i] = q_text(parameter_label(f, inst, i, false));
    return types;
}

static const char *signature(QList *types, const char *result, unsigned outcomes, Function *f, Instance *instance) {
    Buffer out = {0};
    if (types->count != 1) q_write(&out, "(");
    for (unsigned i = 0; i < types->count; ++i) {
        if (i) q_write(&out, ", ");
        q_write(&out, types->items[i].data.text);
    }
    if (types->count != 1) q_write(&out, ")");
    q_write(&out, " -> ");
    q_write(&out, result);
    if (outcomes & NONE) q_write(&out, "?");
    if (outcomes & ERROR) q_write(&out, " err");
    if (outcomes & PANIC) q_write(&out, " panic");
    q_write(&out, pointer_summary(f, instance));
    return q_finish(&out);
}

static void add_declaration(QFacts *facts, QFunction *info) {
    Function *f = info->function;
    QLocation where = info->where;
    QTable *tables = facts->index->tables;
    bool generic = f->scheme != NULL, reachable = false, unsafe = false;
    QList *params = q_array((unsigned)f->count);
    for (int i = 0; i < f->count; ++i) {
        params->items[i] = q_text(f->params[i].name->text);
        if (!f->params[i].type) generic = true;
    }
    Type result = f->result;
    unsigned outcomes = f->outcomes;
    for (Instance *i = f->specializations; i; i = i->sibling) {
        reachable |= i->reachable;
        unsafe |= (i->direct_effects & (1u << EFFECT_UNSAFE)) != 0;
        outcomes |= i->outcomes;
        if (!f->result) result = i == f->specializations || result == i->result ? i->result : UNKNOWN;
    }
    Instance *single = f->specializations;
    if (single && (single->sibling || f->scheme)) single = NULL;
    QList *types = q_parameter_types(f, single);
    bool exported = !f->test && !trial_generator(f) && !f->implicit && !info->generated && !private_name(f->name) &&
                    (!f->receiver || !private_name(f->receiver->name));
    const char *declared = declared_result_label(f);
    const char *result_name = declared ? declared : access_text(result, f->result_access);
    Q_ROW(&tables[QT_FUNCTIONS], q_text(info->name), q_text(signature(types, result_name, outcomes, f, NULL)),
          q_bool(unsafe), q_bool(generic), q_bool(info->tested), q_bool(exported), q_bool(reachable),
          q_text(f->receiver ? f->receiver->name->text : NULL), q_text(result_name), q_list(params),
          q_list(types), q_text(info->symbol), q_bool(f->implicit || info->generated), Q_AT(where));
    if (f->test)
        Q_ROW(&tables[QT_TESTS], q_text(info->name), q_list(info->covers), q_text(info->symbol), owner_cell(f),
              q_text(f->example ? "example" : sim_block(f) ? "sim" : property_test(f) ? "property" : "test"),
              q_text(f->example ? f->example->text : NULL), Q_AT(where));
    for (Node *n = f->contracts; n; n = n->next) {
        QLocation clause = q_expression_span(facts, n);
        Q_ROW(&tables[QT_CONTRACTS], q_text(info->name), q_text(n->token->text),
              q_bool(n->mode != 0), q_text(info->symbol), Q_AT(clause));
    }
}

static void add_trace(QFacts *facts, QFunction *info, QueryFact *event, QList *types, QValue key, QValue context) {
    if (event->kind == Q_DB_READ || event->kind == Q_DB_WRITE) return;
    QTable *tables = facts->index->tables;
    QValue name = q_text(info->name);
    if (event->kind == Q_EXPRESSION) {
        QLocation pos = q_expression_span(facts, event->expression);
        Q_ROW(&tables[QT_EXPRS], name, q_text(expression_kind(event->expression->kind)),
              q_text(type_text(event->type)), q_int(event->slot), key, context, Q_AT(pos));
        return;
    }
    if (event->kind == Q_REFERENCE) {
        q_add_reference(facts, info, event, types, type_text(event->type), key, context);
        return;
    }
    QLocation pos = q_location(facts, event->site);
    static const char *const actions[] = {
        [Q_READ] = "read", [Q_WRITE] = "write", [Q_MUTATE] = "mutate", [Q_MOVE] = "move", [Q_END] = "end"
    };
    Q_ROW(&tables[QT_FLOWS], name, q_text(actions[event->kind]),
          event->flow.from ? q_int(event->flow.from) : q_null(),
          event->flow.to ? q_int(event->flow.to) : q_null(), key, context, Q_AT(pos));
}

static void add_effects(QFacts *facts, QFunction *info, Instance *inst, QValue key, QValue context) {
    QLocation pos = info->where;
    QTable *table = &facts->index->tables[QT_EFFECTS];
    for (unsigned i = 0; i < EFFECT_COUNT + 2; ++i) {
        unsigned mask = i < EFFECT_COUNT ? 1u << i : 0;
        unsigned outcome = i == EFFECT_COUNT ? ERROR : i == EFFECT_COUNT + 1 ? NONE : 0;
        if (!(inst->effects & mask) && !(inst->outcomes & outcome)) continue;
        const char *effect = outcome == ERROR ? "err" : outcome == NONE ? "none" : effect_name(i);
        const char *via = NULL;
        if (!(inst->direct_effects & mask)) {
            for (Instruction *op = inst->first; op && !via; op = op->next) {
                for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *callee = target_at(op, j);
                    if ((callee->effects & mask) || (callee->reason_mask & family_mask(outcome) & ~op->handled)) {
                        via = callee->function->name->text;
                        break;
                    }
                }
            }
            for (Resource *r = inst->resources; !via && r; r = r->next)
                if (r->cleanup && (r->cleanup->effects & mask)) via = r->cleanup->function->name->text;
        }
        Q_ROW(table, q_text(info->name), q_text(effect), q_text(via ? "transitive" : "direct"),
              q_text(via), q_bool(!via), q_text(info->symbol), key, context, Q_AT(pos));
    }
}

static void call_references(QFacts *facts, QInstance *item, Instruction *op, const char *kind) {
    for (size_t i = 0; i < target_count(op); ++i) {
        Instance *target = target_at(op, i);
        QFunction *called = q_find_function(facts, target->function);
        QLocation pos = q_call_location(facts, op->token);
        QLocation decl = q_location(facts, called->function->name);
        Q_ROW(&facts->index->tables[QT_REFS], q_text(called->name), q_text(item->owner->name), q_text(kind),
              q_text(access_text(target->result, target->function->result_access)), q_text(called->symbol),
              q_text(decl.span), q_text(item->key), q_text(item->context), Q_AT(pos));
    }
}

static void add_proofs(QFacts *facts, Instance *inst, const char *name, QValue key, QValue context) {
    QTable *table = &facts->index->tables[QT_PROOFS];
    Token *previous = NULL;
    for (Obligation *g = inst->proofs; g; g = g->next) {
        QLocation where = q_expression_span(facts, g->clause);
        QuartzClause *q = g->quartz;
        if (q && q->dependency && q->method != previous) {
            Token *callee = q->dependency->name;
            QLocation decl = q_location(facts, callee);
            QLocation use = q_location(facts, q->method);
            const char *symbol = format("%s::%s", decl.file->path, callee->text);
            Q_ROW(&facts->index->tables[QT_REFS], q_text(callee->text), q_text(name), q_text("proof"),
                  q_text("lemma"), q_text(symbol), q_text(decl.span), key, context, Q_AT(use));
            previous = q->method;
        }
        const char *expression = clause_text(where.file->module, g->clause);
        bool pending = proof_open(g->state);
        Q_ROW(table, q_text(name), q_bool(inst->function->lemma), q_text(proof_kind(g->reason)), q_text(expression),
              q_text(proof_state(g->state)), q_bool(pending), q_text(q ? q->method->text : NULL),
              q_int(q ? q->witnesses : 0), q_int(q ? q->steps : 0), q_int(q ? q->cases : 0), key, context, Q_AT(where));
        if (pending) {
            Token *site = q ? q->method : g->site;
            const char *message = format("unresolved proof in '%s', %s", name, proof_state(g->state));
            query_diagnostic(facts->index, "error", message, site->source->path, site->line, site->column);
        }
    }
}

static void add_instance(QFacts *facts, QInstance *item) {
    QFunction *info = item->owner;
    Instance *inst = item->instance;
    QTable *tables = facts->index->tables;
    QList *types = q_parameter_types(info->function, inst);
    QValue key = q_text(item->key);
    QValue context = q_text(item->context);
    QValue bound = inst->stack_bound > INT64_MAX ? q_null() : q_int((int64_t)inst->stack_bound);
    QLocation where = info->where;
    const char *result = access_text(inst->result, inst->function->result_access);
    Q_ROW(&tables[QT_INSTANCES], q_text(info->name), q_list(types), key, context, q_text(result),
          q_text(signature(types, result, inst->outcomes, info->function, inst)), q_bool(inst->reachable),
          q_int(frame_size(inst)), bound, q_text(info->symbol), Q_AT(where));
    Q_ROW(&tables[QT_COVERAGE], q_text(info->name), q_text("instance"), q_null(), q_null(), key, context,
          q_null(), q_text("unavailable"), q_null(), q_null(), q_bool(false), q_null(), owner_cell(inst->function),
          q_text(""), q_list(q_array(0)), q_text(info->symbol), q_list(types),
          q_text(cover_identity(inst, info->symbol, item->context)), Q_AT(where));
    if (inst->projections) sample_placeholders(&tables[QT_MEASUREMENTS], inst, info, facts, key, context);
    add_effects(facts, info, inst, key, context);
    if (inst->proofs) add_proofs(facts, inst, info->name, key, context);
    for (QueryFact *event = inst->query_facts; event; event = event->next)
        add_trace(facts, info, event, types, key, context);
    for (Projection *p = inst->projections; p; p = p->next)
        for (ProjectionCall *call = p->calls; call; call = call->next)
            call_references(facts, item, call->operation, "projection");
    for (Instruction *op = inst->first; op; op = op->next) {
        call_references(facts, item, op, "call");
        if (!op->reasons) continue;
        QLocation pos = q_location(facts, op->token);
        Failures failures = operation_failures(op);
        for (size_t j = 0; j < failures.types.count; ++j) {
            OutcomeAlternative failure = failures.types.items[j];
            Q_ROW(&tables[QT_CHECKS], q_text(info->name), q_text(type_string(failure.payload)),
                  q_bool(!failure_escapes(inst, op, failure)), key, context, q_bool(!op->inactive), Q_AT(pos));
        }
        for (unsigned reasons = failures.reasons; reasons; reasons &= reasons - 1) {
            Reason code = (Reason)__builtin_ctz(reasons);
            const char *reason = code == R_ABSENT ? "none" : reason_name(code);
            Q_ROW(&tables[QT_CHECKS], q_text(info->name), q_text(reason),
                  q_bool((op->handled & (1u << code)) != 0), key, context, q_bool(!op->inactive), Q_AT(pos));
        }
    }
}

static int source_order(const void *ctx, unsigned a, unsigned b) {
    const QTable *table = ctx;
    for (unsigned i = table->width - 6; i < table->width - 3; ++i) {
        int comparison = q_compare(q_get(table, a, i), q_get(table, b, i));
        if (comparison) return comparison;
    }
    return 0;
}

static bool same_reference(QTable *table, unsigned a, unsigned b) {
    if (source_order(table, a, b)) return false;
    for (unsigned i = 0; i < table->width; ++i)
        if (q_compare(q_get(table, a, i), q_get(table, b, i))) return false;
    return true;
}

static void sort_facts(QTable *table, bool references) {
    for (unsigned i = 1; i < table->count; ++i) {
        int relative = source_order(table, i - 1, i);
        if (relative < 0 || (!relative && (!references || !same_reference(table, i - 1, i)))) continue;
        unsigned *order = q_indices(table->count);
        q_sort(order, table->count, table, source_order);
        unsigned count = table->count;
        if (references) {
            count = 1;
            for (unsigned j = 1; j < table->count; ++j)
                if (!same_reference(table, order[count - 1], order[j])) order[count++] = order[j];
        }
        *table = *q_order(table, order, count, table->width);
        return;
    }
}

QueryIndex *query_index(Program *program) {
    QFacts facts = {.index = q_empty_index()};
    if (!program) return facts.index;
    q_collect_files(&facts, program);
    q_collect_calls(&facts);
    q_collect_bindings(&facts);
    for (Instance *i = program->lemmas; i; i = i->next) {
        Function *f = i->function;
        QLocation where = q_location(&facts, f->name);
        const char *key = format("%s:lemma:%s", where.file->path, f->name->text);
        add_proofs(&facts, i, f->name->text, q_text(key), q_text(""));
        for (Node *n = f->contracts; n; n = n->next) {
            QLocation clause = q_expression_span(&facts, n);
            Q_ROW(&facts.index->tables[QT_CONTRACTS], q_text(f->name->text), q_text(n->token->text),
                  q_bool(true), q_text(key), Q_AT(clause));
        }
    }
    for (unsigned i = 0; i < facts.count; ++i) {
        QFunction *info = facts.functions + i;
        add_declaration(&facts, info);
        for (unsigned j = 0; j < info->count; ++j)
            add_instance(&facts, facts.instances + info->first + j);
    }
    for (unsigned i = 0; i < QT_SOURCES; ++i) sort_facts(&facts.index->tables[i], i == QT_REFS);
    return facts.index;
}
