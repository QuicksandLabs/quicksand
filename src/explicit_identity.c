#include "explicit_data.h"
#include "query_facts.h"
#include "context.h"
#include "context_db.h"
#include "native_ops.h"
#include "native_placement.h"
#include "rows.h"
#include "trial.h"
#include <stdlib.h>

static const char *binding_name(void *data, Binding *binding, Token *site) {
    QFacts *facts = data;
    if (binding && binding->provider && binding->provider->specializations)
        return q_find_function(facts, binding->provider)->symbol;
    if (!binding) {
        for (unsigned i = 0; i < facts->count; ++i)
            if (facts->functions[i].function->name == site) return facts->functions[i].symbol;
    }
    return format("%s::%s", site->source->path, site->text);
}

static void numbers(Hash *hash, const uint64_t *values, size_t count) {
    hash_field(hash, values, count * sizeof(*values));
}

#define NUMBERS(h, ...) numbers(h, (uint64_t[]){__VA_ARGS__}, sizeof((uint64_t[]){__VA_ARGS__}) / sizeof(uint64_t))

static void type_origin(Hash *hash, Type type) {
    NUMBERS(hash, type);
    Record *r = record(type);
    if (!r) return;
    if (r->callable) {
        Function *f = r->callable;
        hash_string(hash, f->module->source.path);
        hash_string(hash, f->owner ? "lambda" : f->name->text);
        uint64_t ordinal = 0;
        for (Function *at = f->module->lambdas; f->owner && at && at != f; at = at->next) ++ordinal;
        NUMBERS(hash, ordinal);
        for (int j = 0; j < r->count; ++j) type_origin(hash, r->fields[j].type);
        return;
    }
    hash_string(hash, type_string(type));
    if (r->module) hash_string(hash, r->module->source.path);
    if (r->capability) {
        const char *name = NULL;
        Token *site = database_origin(type, &name);
        if (site) hash_string(hash, site->source->path);
        hash_string(hash, name ? name : "");
    }
}

static Digest specialization(QFacts *facts, Instance *instance) {
    Hash hash = hash_start();
    Function *function = instance->function;
    hash_string(&hash, q_find_function(facts, function)->symbol);
    hash_string(&hash, context_label(instance, binding_name, facts));
    type_origin(&hash, instance->result);
    NUMBERS(&hash, instance->profile, function->count, function->result_access, function->inlining, function->single_thread);
    NUMBERS(&hash, function->placement, function->optimize_size, function->waitfree, function->host_fp);
    if (function->trial) {
        TrialSettings *trial = function->trial;
        NUMBERS(&hash, trial->cases, trial->duration, trial->size, trial->has_size, trial->draws,
                trial->generator, trial->automatic);
    }
    if (function->section) hash_string(&hash, function->section->section->name);
    for (int j = 0; j < function->count; ++j) {
        type_origin(&hash, instance->args[j]);
        NUMBERS(&hash, function->params[j].copy, function->params[j].atomic, instance->text_access ? instance->text_access[j] : TEXT_READ);
        if (function->params[j].shape) NUMBERS(&hash, parameter_shape(instance, j));
    }
    return hash_end(&hash);
}

static void edge(Hash *hash, const Digest *keys, Instance *target) {
    if (target) hash_field(hash, keys[target->ordinal].bytes, sizeof(Digest));
    else hash_field(hash, "", 0);
}

static void dispatch(Hash *hash, const Digest *keys, Dispatch *set) {
    NUMBERS(hash, set != NULL);
    if (!set) return;
    NUMBERS(hash, set->base ? set->base->type : 0, set->profile, set->count, set->text_views);
    if (set->contract) hash_string(hash, set->contract->name->text);
    for (size_t i = 0; i < set->count; ++i) {
        if (set->receivers && set->receivers[i]) type_origin(hash, set->receivers[i]->type);
        edge(hash, keys, set->targets[i]);
    }
}

static Digest behavior(const Digest *keys, Instance *i, bool main) {
    Hash hash = hash_start();
    edge(&hash, keys, i);
    edge(&hash, keys, i->mock_contract);
    dispatch(&hash, keys, i->entry_dispatch);
    type_origin(&hash, i->result);
    NUMBERS(&hash, main, i->exported, i->external_variant, i->outcomes, i->reason_mask, i->effects, i->direct_effects,
            i->needs_cleanup, i->arguments, i->results, i->reachable, i->retained, i->stack_bound,
            i->frame_bytes, i->slots, i->recursive, i->has_handlers, i->has_precheck, i->tail_slots);
    ScalarLocals *locals = i->scalar_locals;
    for (unsigned j = 0; locals && j < locals->count; ++j) {
        ScalarLocal *local = locals->items + j;
        hash_string(&hash, local->name->text);
        NUMBERS(&hash, local->first, local->type->slots);
    }
    for (Resource *r = i->resources; r; r = r->next) {
        NUMBERS(&hash, r->slot, r->flag, r->destroyer_input, r->record->type);
        edge(&hash, keys, r->cleanup);
    }
    for (Instruction *op = i->first; op; op = op->next) {
        NUMBERS(&hash, op->op, op->profile, op->direction, op->inactive, op->dst, op->a, op->b, op->c, op->imm,
                op->target != NULL, op->target ? op->target->block : 0,
                op->op == BORROW_VIEW && op->receiver ? op->receiver->type : 0,
                op->contract ? op->contract->type : 0, op->resource != NULL, op->resource ? op->resource->slot : 0,
                op->handled, op->reasons, op->required, op->discharged, op->native, op->discarded, op->narrow, op->tail,
                op->split_result, op->fixed_condition, op->region_boundary, op->form, op->encoding,
                op->form == CONSTANT_DIVISOR ? op->divisor : 0);
        if (op->op == TRIAL) {
            TrialSite *site = op->trial;
            NUMBERS(&hash, site->action, site->type, site->flags, site->alternatives, site->low, site->high);
            if (site->name) hash_field(&hash, site->name->text, site->name->length);
            if (site->sequence) hash_field(&hash, site->sequence->alphabet, site->sequence->count);
            if (site->pattern) hash_field(&hash, site->pattern, trial_pattern_bytes(*site->pattern));
            if (site->pin) {
                for (TrialPin *part = site->pin->fields; part; part = part->next) {
                    NUMBERS(&hash, part->site->local, part->value);
                    if (part->count) hash_field(&hash, part->items, part->count * sizeof(uint64_t));
                }
            }
        }
        if (op->op == LABEL) NUMBERS(&hash, op->target->switch_slot, op->target->hoist, op->target->bounded_loop);
        if ((op->op == ATOMIC_OP || op->op == ATOMIC_ADDRESS) && op->cell) {
            hash_string(&hash, op->cell->name->source->path);
            hash_string(&hash, op->cell->name->text);
            NUMBERS(&hash, op->cell->type, op->cell->initial);
        }
        if (op->op == TEXT || op->op == TEXT16)
            hash_field(&hash, op->text, op->imm * (op->op == TEXT16 ? 2 : 1));
        if (op->op == TEXT_FORMAT) hash_field(&hash, op->text, op->imm & TEXT_PARTS);
        if (op->op == ROW_NEW) hash_field(&hash, op->text, row_metadata(op));
        if ((op->op == NODE_NEW || op->op == POOL_NEW) && op->node_layout)
            hash_field(&hash, op->node_layout, node_layout_bytes(op->node_layout->count));
        if (op->op == STACK_ARGS || op->op == ARRAY_STORAGE) {
            NUMBERS(&hash, op->spreads);
            if (op->contract) hash_field(&hash, op->pack_layout, row_metadata(op));
        }
        if (op->op == INVOKE && op->callee && op->callee->text_access) {
            for (int j = 0; j < op->callee->function->count; ++j) {
                unsigned required = op->callee->text_access[j];
                if (!required) continue;
                unsigned access = op->actual_access ? op->actual_access[j] : TEXT_READ;
                if (access >= TEXT_FORWARD) {
                    unsigned index = access - TEXT_FORWARD;
                    if (!i->text_access || index >= (unsigned)i->function->count)
                        fatal("invalid text access forwarding");
                    access = i->text_access[index];
                }
                NUMBERS(&hash, j, required, access);
            }
        }
        edge(&hash, keys, op->callee);
        dispatch(&hash, keys, op->dispatch);
    }
    for (QueryFact *fact = i->query_facts; fact; fact = fact->next) {
        if (fact->kind == Q_EXPRESSION || fact->kind == Q_REFERENCE) {
            NUMBERS(&hash, fact->kind, fact->type);
            if (fact->kind == Q_REFERENCE) hash_string(&hash, fact->declaration->text);
        }
    }
    return hash_end(&hash);
}

static int compare_digests(const void *left, const void *right) {
    return memcmp(left, right, sizeof(Digest));
}

static void function_checks(Program *program, ExplicitProject *project, const Digest *instances) {
    unsigned count = 0;
    for (Module *m = program->modules; m; m = m->next)
        for (Function *f = m->functions; f; f = f->next) ++count;
    if (count > MAX_INSTANCES) return;
    project->check_count = count;
    project->checks = allocate((size_t)count * sizeof(Digest));
    for (Module *m = program->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            if (f->ordinal >= count) fatal("unstable explicit declaration identity");
            size_t n = 0;
            for (Instance *i = f->specializations; i; i = i->sibling) ++n;
            if (!n) continue;
            if (n == 1) {
                project->checks[f->ordinal] = instances[f->specializations->ordinal];
                continue;
            }
            Digest *members = allocate(n * sizeof(Digest));
            size_t at = 0;
            for (Instance *i = f->specializations; i; i = i->sibling) members[at++] = instances[i->ordinal];
            qsort(members, n, sizeof(Digest), compare_digests);
            project->checks[f->ordinal] = digest(members, n * sizeof(Digest));
        }
    }
}

Digest explicit_identity(Program *program, ExplicitProject *project) {
    QFacts facts = {.index = q_empty_index()};
    q_collect_files(&facts, program);
    size_t n = (size_t)program->instance_count;
    Digest *keys = allocate(n * sizeof(Digest)), *instances = allocate(n * sizeof(Digest));
    for (size_t i = 0; i < n; ++i) {
        if (i != program->ordered[i]->ordinal) fatal("unstable instance ordering");
        keys[i] = specialization(&facts, program->ordered[i]);
    }
    for (size_t i = 0; i < n; ++i)
        instances[i] = behavior(keys, program->ordered[i], program->ordered[i] == program->main);
    if (project) function_checks(program, project, instances);
    qsort(instances, n, sizeof(Digest), compare_digests);
    Hash h = hash_start();
    NUMBERS(&h, program->arch, program->cpu, program->model, program->explicit_target, program->numa_target, program->library,
            program->proof_budget, program->written_budget, n);
    hash_field(&h, instances, n * sizeof(Digest));
    for (Module *m = program->modules; m; m = m->next) {
        hash_string(&h, m->source.path);
        for (Function *f = m->functions; f; f = f->next) {
            hash_string(&h, q_find_function(&facts, f)->symbol);
            NUMBERS(&h, f->count, f->test, f->transaction, f->heap_limit, f->stack_limit, f->depth_limit);
        }
        for (Record *r = m->records; r; r = r->next) {
            type_origin(&h, r->type);
            NUMBERS(&h, r->slots, r->bytes, r->alignment, r->tag_type, r->tag_bits, r->count);
            for (int i = 0; i < r->count; ++i) {
                Field *field = r->fields + i;
                NUMBERS(&h, field->type, field->offset, field->tag, field->merged);
                if (field->name) hash_string(&h, field->name->text);
            }
        }
    }
    return hash_end(&h);
}
