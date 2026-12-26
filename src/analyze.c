#include "check.h"
#include "task_layout.h"
#include "native_outcome.h"
#include "outcome_text_origin.h"
#include "text_call_loan.h"
#include "unit.h"
#include "pointers.h"
#include "links.h"
#include "proof.h"
#include "quartz.h"
#include "lean.h"
#include "context.h"
#include "context_db.h"
#include "effects.h"
#include "heap_proof.h"
#include "native_snapshot_move.h"
#include "pipeline.h"
#include "principal.h"
#include "parallel_loop.h"
#include "incremental.h"
#include "native_target.h"
#include "coverage.h"
#include "trial.h"
#include "coverage_requirements.h"
#include "native_ops.h"
#include "instruction_slots.h"
#include "range.h"
#include "usage.h"
#include "notebook.h"
#include <string.h>

static void unify_returns(Check *s) {
    Instance *instance = s->instance;
    Type target = instance->result;
    for (Instruction *i = instance->first; i; i = i->next) {
        if (i->tail && i->imm != NEVER && i->imm != target)
            error(i->token, "become needs the exact return type %s", type_string(target));
        Record *refined = i->op == FINISH ? record(i->imm) : NULL;
        if (refined && refined->refinement && record(target) != refined)
            i->imm = refined->fields[0].type | (i->imm & TAINT);
        if (i->op != FINISH || unqualified(i->imm) == unqualified(target) || string(target)) continue;
        if (!type_concrete_subtype(i->imm, target)) error(i->token, "incompatible return types");
        if (pointer_type(target)) {
            i->imm = target;
            continue;
        }
        if (record(target)) {
            if (!record(target)->count) i->a = 0;
            i->imm = target;
            continue;
        }
        Instruction *finish = allocate(sizeof(Instruction));
        *finish = *i;
        i->op = CONVERT;
        i->dst = slots(s, i->token, 1);
        i->imm |= target << 8;
        i->next = finish;
        finish->a = i->dst;
        finish->imm = target;
        if (instance->last == i) instance->last = finish;
        i = finish;
    }
}

static void lower_body(Program *program, Instance *instance, int depth) {
    uint64_t started = program->timings ? nanos() : 0;
    instance->locals = NULL;
    instance->scalar_locals = NULL;
    instance->import_uses = NULL;
    instance->external_imports = false;
    instance->restored = false;
    instance->reuse = NULL;
    instance->storage = NULL;
    instance->whole_text_borrows = NULL;
    instance->whole_text_plan = NULL;
    instance->worker_owned_text_slots = instance->worker_borrowed_text_slots = NULL;
    instance->full_slots = instance->whole_slots = instance->unique_whole_slots = instance->static_text_slots = instance->borrowed_span_words = instance->packed_slots = instance->view_list_slots = instance->unique_packed_slots = instance->header_list_slots = instance->owned_text_table_slots = instance->frame_bytes = instance->saved = instance->compact_frame = instance->call_stack_bytes = 0;
    instance->no_calls = false;
    instance->query_facts = NULL;
    instance->projections = NULL;
    instance->proofs = NULL;
    instance->result_uses = NULL;
    instance->stack_args = NULL;
    instance->arrays = instance->repeated_arrays = instance->format_bounds = false;
    instance->tail_slots = 0;
    instance->tail_text_cells = instance->tail_list_cells = 0;
    instance->tail_borrow_text_arguments = instance->tail_take_list_arguments = 0;
    instance->tail_collection_packet = false;
    instance->tail_loop = instance->compact_call = instance->typed_arguments = instance->typed_text_borrowed = instance->typed_text_unique_result = instance->typed_list_result = instance->typed_list_unique_result = instance->typed_list_borrowed_result = instance->typed_piece_result = instance->compact_raw_known = instance->compact_raw_safe = instance->accounted_calls = instance->static_stack = instance->typed_register_result = instance->typed_register_span_result = instance->task_word_packet = instance->task_reason_values = instance->task_reason_owned = instance->thread_word_packet = false;
    instance->native_frame_register_result = false;
    instance->parallel_word_packet = instance->parallel_output_packet = false;
    instance->typed_register_arguments = 0;
    instance->typed_table_result = TABLE_RESULT_NONE;
    instance->typed_text_arguments = instance->typed_list_arguments = instance->typed_text_spans = instance->typed_fixed_arguments = instance->typed_table_arguments = 0;
    instance->typed_list_take_arguments = 0;
    instance->typed_text_result = TEXT_HOME_VALUE;
    instance->escapes = NULL;
    instance->uses = NULL;
    instance->tasks = NULL;
    instance->pointers = NULL;
    Function *f = instance->function;
    Type declared = declared_result(instance);
    Node *body = function_body(program, f);
    instance->seed_result = UNKNOWN;
    instance->principal_gap = NULL;
    PrincipalThreadSeed thread_seed = {0};
    if (declared) {
        instance->result = declared;
        if (program->explain_type_seed) instance->principal_gap = "explicitly declared result, not inferred";
    } else if (f->resumable) {
        instance->result = instance->seed_result = VOID;
    } else if (!f->implicit && !f->test &&
               (!program->skip_type_seed || program->explain_type_seed)) {
        bool recursive = false;
        instance->seed_result = principal_result_seed(program, f, instance->args, type_arguments(instance), instance->context, &recursive,
            program->explain_type_seed ? &instance->principal_gap : NULL, &thread_seed);
        if (instance->seed_result) instance->result = instance->seed_result;
        else if (program->require_algebraic_result && !thread_seed.worker)
            error(f->name, "unresolved algebraic result for '%s': %s", f->name->text,
                  instance->principal_gap ? instance->principal_gap : "no principal representation");
    } else if (program->explain_type_seed) {
        instance->principal_gap = "declaration outside the current principal result inference";
    }
    instance->first = instance->last = NULL;
    instance->resources = NULL;
    instance->fold_work = 0;
    instance->text_access = NULL;
    instance->result_text_view = false;
    instance->observed_text_result = UNKNOWN;
    instance->text_observer_caller = false;
    instance->text_result_aliases = 0;
    instance->table_key_result_loans = instance->table_value_result_loans = 0;
    instance->reason_mask = 0;
    instance->outcome_result = f->outcome_row;
    instance->outcome_active = (OutcomeRow){0};
    instance->tail_outcomes = instance->dispatch_outcomes = NULL;
    instance->cpu_outcome_packet = false;
    instance->outcome_uses = NULL;
    instance->outcome_text_slots = instance->outcome_list_slots = instance->outcome_header_slots = NULL;
    instance->native_reason_span_slots = instance->native_unique_text_slots = NULL;
    instance->worker_text_return = instance->worker_return_prior_arguments = false;
    instance->typed_text_take_arguments = 0;
    instance->typed_header_arguments = instance->typed_row_arguments = 0;
    instance->immortal_header_list_slots = NULL;
    instance->outcome_row_sources = NULL;
    instance->row_plan = instance->nested_header_plan = NULL;
    instance->outcome_call_owned_text_slots = NULL;
    instance->outcome_list_take_arguments = 0;
    instance->outcome_call_list_slots = NULL;
    instance->outcome_scalar_range_arguments = 0;
    instance->outcome_list_borrow_slots = NULL;
    instance->diagnostic_stride = instance->diagnostic_result_stride = instance->diagnostic_scope_stride = 0;
    instance->typed_return_mask = instance->legacy_custom_mask = 0;
    instance->outcome_register = instance->outcome_leaf = instance->native_cell_pointers = instance->has_scalar_slices = instance->has_row_slices = false;
    instance->active = true;
    instance->slots = 1;
    Check state = {.program = program, .module = f->module, .instance = instance, .usage = instance,
                   .context = instance->context, .call_depth = depth, .profile = instance->profile,
                   .encoding = f->optimize_size ? ENCODE_SHORT : 0};
    if (f->scheme) state.bindings = (TypeBindings){f->scheme, type_arguments(instance)};
    for (int i = 0; i < f->count; ++i) {
        int slot = slots(&state, f->params[i].name, value_slots(instance->args[i]));
        if (record(instance->args[i]) && record(instance->args[i])->links)
            error(f->params[i].name, "a linked node cannot be passed by value");
        if (pool_layout(instance->args[i])) error(f->params[i].name, "a pool owner cannot be passed by value");
        bool self = !i && instance_method(f);
        bool shared = self && !updates_receiver(f) &&
                      (f->member || linear(instance->args[i]) || record(instance->args[i])->view_of);
        Variable *var = declare(&state, f->params[i].name, reference(slot, instance->args[i]),
                                shared || view_list(instance->args[i]));
        var->parameter = true;
        var->capture = f->params[i].captured && !f->params[i].reference;
        var->reference = f->params[i].reference;
        var->bound = callable_bound(f, i);
        if (pointer_type(var->ref.type) || borrowed_record(var->ref.type)) pointer_parameter(&state, var, i);
        if (f->params[i].atomic) {
            var->atomic = f->params[i].atomic;
            var->ref.stack_atomic = true;
            var->immutable = true;
        }
        if (f->parallel && f->params[i].name != f->parallel->output) var->immutable = true;
        var->ref.shape = parameter_shape(instance, i);
        var->keywords = f->params[i].rest == KEYWORD_REST;
        if (type_contains_text_views(var->ref.type) && !string(var->ref.type)) {
            var->ref.contains_views = true;
            var->ref.text_owner = (uint16_t)slot;
        }
        if (string(var->ref.type)) {
            if (!instance->text_access) instance->text_access = allocate((size_t)f->count);
            Param param = f->params[i];
            instance->text_access[i] = param.copy ? TEXT_READ : param.text_access;
            var->ref.access = var->ref.text_view ? TEXT_READ : param.type ? param.text_access : param.copy ? TEXT_GROW : TEXT_FORWARD + i;
            if (!param.copy) {
                var->ref.text_owner = (uint16_t)slot;
                var->ref.text_persistent = true;
            } else if (var->ref.text_view) var->ref.text_local_borrow = true;
        }
    }
    instance->arguments = instance->slots - 1;
    Record *outputs = output_fields(instance);
    if (is_constructor(f)) slots(&state, f->name, value_slots(instance->result));
    else if (outputs) slots(&state, f->name, value_slots(instance->result));
    if (instance->pointers && instance->pointers->links) pool_parameters(&state);
    for (int j = 0; j < f->count; ++j) {
        if ((j || !instance_method(f)) && linear(instance->args[j])) {
            Token *t = f->params[j].name;
            if (f->recursion) unsupported(t, "recursion limits on linear transfers");
            acquire_resource(&state, t, lookup(&state, t, false)->ref, true);
        }
    }
    if (instance_method(f) && record(instance->args[0])->view_of) {
        Variable *self = lookup(&state, f->params[0].name, false);
        Record *receiver = f->receiver;
        if (generic_record(receiver)) receiver = record(instance->args[0])->view_of;
        else state.virtual_self = self->ref.slot;
        int count = value_slots(receiver->type);
        int start = slots(&state, f->name, count);
        if (receiver->count)
            emit(&state, f->name, OPEN_VIEW, start, self->ref.slot, 0, receiver->type);
        else emit(&state, f->name, CONSTANT, start, 0, 0, 0);
        self->ref = reference(start, receiver->type);
        if (borrowed_record(receiver->type)) borrow_parameter(&state, self, 0);
    }
    if (instance_method(f)) {
        state.receiver = lookup(&state, f->params[0].name, false);
        bind_fields(&state, f);
    }
    state.parameters = state.vars;
    if (program->contexts) enter_context(&state);
    check_preconditions(&state, f, NULL);
    if (is_constructor(f)) begin_constructor(&state, f);
    else if (outputs) bind_results(&state, outputs);
    if (f->resumable) resumable_start(&state, f);
    bool complete = statement(&state, body);
    if (f->resumable) {
        resumable_finish(&state, f);
        complete = true;
        state.bare_return = true;
    }
    if (!complete && updates_receiver(f)) finish_receiver(&state, f->name);
    else if (!complete && outputs) finish_results(&state, f->name, (Ref){0});
    else if (!complete) {
        if (state.returned || (declared && declared != VOID)) error(f->name, "missing return on a reachable path");
        check_postconditions(&state, reference(0, VOID));
        emit(&state, f->name, FINISH, 0, 0, 0, VOID);
    }
    if (!declared) {
        Type checked = state.return_bounds.representation ? state.return_bounds.representation :
            state.bare_return || !complete ? VOID : NEVER;
        if (thread_seed.worker) {
            // The solver supplied the exact invariant worker signature.
            // The nominal handle record is interned only when this body
            // actually specializes that worker; verify its identity now.
            Record *handle = record(checked);
            Instance *worker = handle ? handle->worker : NULL;
            bool same = worker && !handle->scoped_worker && worker->function == thread_seed.worker &&
                worker->result == thread_seed.result && worker->profile == instance->profile &&
                !worker->borrow_layout && !worker->mock_contract && thread_seed.contexts &&
                (unsigned)worker->function->count == thread_seed.count &&
                (!thread_seed.count || !memcmp(worker->args, thread_seed.args, thread_seed.count * sizeof(Type)));
            for (PrincipalThreadContext *c = thread_seed.contexts; same && c; c = c->next)
                same = worker->context == c->context || (program->contexts && context_matches(program, worker, c->context));
            if (same) instance->seed_result = checked;
            else {
                instance->principal_gap = "principal thread signature did not match the actual worker specialization";
                if (program->require_algebraic_result) error(f->name, "%s", instance->principal_gap);
            }
        }
        // Index-pointer representation is still chosen by the native borrow
        // checker; it is not a difference in the source-level pointee type.
        if (pointer_type(instance->seed_result) && pointer_type(checked) &&
            (instance->seed_result ^ checked) == INDEX_POINTER)
            instance->seed_result = checked;
        if (instance->seed_result && instance->seed_result != checked)
            error(f->name, "lowered return representation %s does not match the algebraic result %s",
                  type_string(checked), type_string(instance->seed_result));
        instance->result = instance->seed_result ? instance->seed_result : checked;
    } else if (pointer_type(declared)) {
        instance->result |= state.return_bounds.representation & INDEX_POINTER;
    }
    if (f->member && instance->result == VOID && !updates_receiver(f))
        error(f->name, "a getter or operator must return a value");
    if (operator_function(f) && (f->member->code == CONTAINS || (f->member->code >= EQ && f->member->code <= GE)) &&
        instance->result != NEVER && unqualified(instance->result) != BOOL)
        error(f->name, "comparison operator must return bool");
    unify_returns(&state);
    if (f->receiver && !f->member) transfer_receiver(&state);
    if (instance->pointers) close_nodes(&state);
    instance->results = value_slots(transfer_type(instance));
    Obligation *goals = instance->proofs;
    instance->proofs = NULL;
    while (goals) {
        Obligation *next = goals->next;
        goals->next = instance->proofs;
        instance->proofs = goals;
        goals = next;
    }
    instance->active = false;
    if (started) instance->inference_ns += nanos() - started;
}

/* Deferred interface tables may discover concrete failure types after a
 * caller was first checked. Rebuild that caller's typed match rather
 * than silently leaving its payload scratch and cases incomplete. */
static bool missing_call_outcome(Instance *i, Instruction *op) {
    size_t targets = op->dispatch ? target_count(op) : 1;
    OutcomeUse *use = i->outcome_uses;
    while (use && use->op != op) use = use->next;
    OutcomeRow arrived = use ? use->arrived : (OutcomeRow){0};
    for (size_t j = 0; j < targets; ++j) {
        Instance *target = op->dispatch ? target_at(op, j) : op->callee;
        OutcomeRow row = outcome_result_row(target);
        for (size_t k = 0; k < row.count; ++k) {
            OutcomeAlternative item = row.items[k];
            uint16_t tag;
            if (item.payload && !outcome_row_tag(arrived, item, &tag)) return true;
        }
    }
    return false;
}

static void stabilize_results(Program *program) {
    bool changed;
    int rounds = 0;
    do {
        changed = false;
        if (program->pending_slots) complete_dispatch(program);
        for (Instance *i = program->instances; i; i = i->next) {
            if (i->refresh_receiver || (i->mock_contract && i->result != i->mock_contract->result)) {
                lower_body(program, i, 0);
                changed = true;
                continue;
            }
            if (i->no_calls) continue;
            for (Instruction *op = i->first; op; op = op->next) {
                if ((op->op != INVOKE && op->op != TASK_AWAIT) || !op->callee) continue;
                if (op->imm == transfer_type(op->callee) &&
                    op->writes_receiver == !!op->callee->receiver_result &&
                    (!program->has_typed_failures || !missing_call_outcome(i, op))) continue;
                if (rounds > program->instance_count * 16)
                    error(op->token, "recursive results do not converge, annotate '%s'", i->function->name->text);
                lower_body(program, i, 0);
                changed = true;
                break;
            }
        }
        ++rounds;
    } while (changed || program->pending_slots);
}

static void specialize_physical_outcomes(Program *program) {
    unsigned rounds = 0;
    while (discover_native_outcome_variants(program)) {
        if (++rounds > 16) fatal("physical outcome alternatives did not stabilize");
        bool rebuilt = false;
        for (Instance *i = program->instances; i; i = i->next) {
            bool mixed = false;
            for (Instruction *op = i->first; op; op = op->next)
                if (op->op == CATCH && op->dst && native_outcome_variants(typed_outcome_payload(op))) {
                    mixed = true;
                    break;
                }
            if (!mixed) continue;
            lower_body(program, i, 0);
            rebuilt = true;
        }
        if (rebuilt) stabilize_results(program);
    }
}

Instance *specialize(Program *program, Function *f, Type *args, int depth) {
    return specialize_context(program, f, args, depth, NULL);
}

Instance *specialize_context(Program *program, Function *f, Type *args, int depth, Context *context) {
    return specialize_profile(program, f, args, depth, context, 0);
}

Instance *specialize_profile(Program *program, Function *f, Type *args, int depth, Context *context,
                             unsigned profile) {
    return specialize_sizes(program, f, args, depth, context, profile, NULL);
}

static bool compatible_sizes(Instance *i, const Type *bindings) {
    if (!i->sizes) return true;
    for (unsigned j = 0; j < i->function->scheme->count; ++j)
        if (i->sizes[j] && (i->sizes[j] | SIZE_ARGUMENT) != bindings[j]) return false;
    return true;
}

typedef struct InstanceChunk {
    unsigned used, capacity;
    Instance items[];
} InstanceChunk;

static Instance *new_instance(Program *program, Function *f, const Type *args) {
    if (++program->instance_count > MAX_INSTANCES)
        error(f->name, "specialization limit reached, check for unbounded recursion");
    InstanceChunk *chunk = program->instance_chunk;
    if (!chunk || chunk->used == chunk->capacity) {
        unsigned n = program->instance_count < 256 ? (unsigned)program->instance_count : 256;
        chunk = allocate(sizeof(*chunk) + n * sizeof(Instance));
        chunk->capacity = n;
        program->instance_chunk = chunk;
    }
    Instance *i = &chunk->items[chunk->used++];
    i->function = f;
    i->sibling = f->specializations;
    f->specializations = i;
    if (f->count) {
        size_t bytes = (size_t)f->count * sizeof(Type);
        i->args = allocate(bytes);
        memcpy(i->args, args, bytes);
    }
    i->next = program->instances;
    program->instances = i;
    return i;
}

Instance *deferred_instance(Program *program, Function *f, const Type *args) {
    Instance *i = new_instance(program, f, args);
    if (program->contexts) i->context = function_context(program, f, NULL);
    i->result = VOID;
    i->active = i->recursive = true;
    i->pointers = allocate(sizeof(PointerSummary));
    i->pointers->writes = 1;
    return i;
}

Instance *specialize_sizes(Program *program, Function *f, Type *args, int depth, Context *context,
                           unsigned profile, const Type *bindings) {
    return specialize_layout(program, f, args, depth, context, profile, bindings, NULL);
}

Instance *specialize_layout(Program *program, Function *f, Type *args, int depth, Context *context,
                            unsigned profile, const Type *bindings, const BorrowLayout *layout) {
    bool dimensions = f->scheme && f->scheme->dimensions;
    if (dimensions && !bindings) error(f->name, "generic size requires a fixed argument");
    Type constructed = UNKNOWN;
    if (is_constructor(f) && generic_record(f->receiver)) {
        if (!bindings) error(f->name, "missing generic constructor arguments");
        constructed = apply_type(f->name, f->receiver, bindings, f->scheme->count);
    }
    Instance *signature = f->constraint ? mock_contract(program, f, args, depth, context, profile) : NULL;
    if (program->contexts) context = function_context(program, f, context);
    size_t bytes = (size_t)f->count * sizeof(Type);
    unsigned count = 0;
    for (Instance *i = f->specializations; i; i = i->sibling) {
        ++count;
        if (profile != i->profile || signature != i->mock_contract || (bytes && memcmp(i->args, args, bytes))) continue;
        if (!!layout != !!i->borrow_layout || (layout && (layout->size != i->borrow_layout->size ||
            memcmp(layout->bits, i->borrow_layout->bits, layout->size)))) continue;
        if (dimensions && !compatible_sizes(i, bindings)) continue;
        if (constructed && i->result != constructed) continue;
        if (i->context != context && !context_matches(program, i, context)) continue;
        if (i->active) {
            i->recursive = true;
            if (!i->result && !program->skip_type_seed) {
                bool recursive = false;
                Type seed = principal_result_seed(program, f, i->args, type_arguments(i), i->context, &recursive,
                    program->explain_type_seed ? &i->principal_gap : NULL, NULL);
                if (recursive) i->result = i->seed_result = seed;
            }
            if (!i->result) error(f->name, "recursive result is unresolved, annotate '%s'", f->name->text);
        }
        return i;
    }
    if (count >= 64 || f->constraint) enforce_instances(f, args, context, count + 1);
    if (depth > MAX_DEPTH) error(f->name, "specialization limit reached, check for unbounded recursion");
    if (program->principal_function == f) principal_check_call(program, f, args, bindings, context);
    Instance *instance = new_instance(program, f, args);
    instance->profile = (uint8_t)profile;
    instance->mock_contract = signature;
    instance->borrow_layout = layout;
    instance->context = context;
    if (dimensions) {
        uint32_t *sizes = allocate(f->scheme->count * sizeof(*sizes));
        for (unsigned j = 0; j < f->scheme->count; ++j) {
            if (!f->scheme->formals[j].dimension) continue;
            sizes[j] = bindings[j] & ~SIZE_ARGUMENT;
            if (!(bindings[j] & SIZE_ARGUMENT) || !sizes[j]) error(f->name, "generic size requires a fixed argument");
        }
        instance->sizes = sizes;
    }
    if (bindings && f->scheme) {
        for (unsigned j = 0; j < f->scheme->count && !instance->callable_types; ++j) {
            if (f->scheme->formals[j].anchor >= 0) continue;
            Type *types = allocate(f->scheme->count * sizeof(Type));
            memcpy(types, bindings, f->scheme->count * sizeof(Type));
            instance->callable_types = types;
        }
    }
    instance->result = constructed ? constructed : declared_result(instance);
    if (!restore_checks(program, instance)) lower_body(program, instance, depth);
    return instance;
}

static void check_outcomes(Program *program) {
    for (Instance *i = program->instances; i; i = i->next) {
        Function *f = i->function;
        if (f->count && linear(i->args[0]) && record(i->args[0])->failure == f &&
            ((i->reason_mask & (ERROR_MASK | ABSENT_MASK)) || (f->outcomes & (NONE | ERROR))))
            error(f->name, "failure destroyer must not propagate err or none");
        for (Resource *r = i->resources; r && !i->allocation; r = r->next)
            if (r->cleanup && (r->cleanup->effects & (1u << EFFECT_ALLOC))) i->allocation = r->name;
        for (Instruction *op = i->first; op; op = op->next) {
            unsigned reasons = op->reasons;
            if (!i->allocation && op->op != FAIL && op->op != INVOKE && (reasons & (1u << E_MEMORY))) i->allocation = op->token;
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *callee = target_at(op, j);
                if (!i->allocation && (callee->effects & (1u << EFFECT_ALLOC))) i->allocation = op->token;
                reasons |= call_reasons(op, callee);
                if (op->dispatch && !op->dispatch->base &&
                    (transfer_type(callee) != op->imm || callee->arguments != op->callee->arguments ||
                     op->writes_receiver != !!callee->receiver_result))
                    error(callee->function->name, "target variants require a common signature");
                if (op->dispatch && op->dispatch->base) {
                    Function *base = op->dispatch->contract;
                    if (callee->receiver_result || callee->result != op->imm || callee->arguments != op->callee->arguments)
                        error(callee->function->name, "dynamic override requires a common method signature");
                    Record *receiver = callee->function->receiver;
                    if (receiver && receiver->callable) continue;
                    if (base->result && (families(callee->reason_mask) & ~base->outcomes))
                        error(callee->function->name, "dynamic override can propagate an undeclared outcome");
                    if (failures_exceed(base, plain_reasons(callee), outcome_result_row(callee)))
                        error(callee->function->name, "dynamic override can propagate an undeclared failure type");
                }
            }
            op->reasons = reasons;
            if (target_count(op))
                for (unsigned r = op->paused_region; r && r <= i->paused_region_count; r = i->paused_regions[r - 1].parent) {
                    PausedRegion *region = &i->paused_regions[r - 1];
                    region->escaping |= reasons & ~(op->handled & ~region->entry_handled);
                }
            if (op->op == IF_TAG || op->op == IF_REASON) i->has_handlers = true;
            if (op->op == CHECK_SCOPE) i->has_precheck = true;
            if (op->required & reasons)
                error(op->token, "catch-all requires a separate %s arm",
                      op->required & reasons & ABSENT_MASK ? "none" : "panic");
        }
        if (i->lowered) {
            for (Instruction *op = i->lowered->body.first; op; op = op->next)
                for (size_t j = 0; j < target_count(op); ++j)
                    op->reasons |= call_reasons(op, target_at(op, j));
        }
        i->outcomes = families(i->reason_mask);
        if (i->mock_contract && (i->reason_mask & ~i->mock_contract->reason_mask))
            error(f->name, "mock of '%s' can propagate an undeclared outcome", f->name->text);
        for (unsigned r = 0; r < i->paused_region_count; ++r) {
            PausedRegion *region = &i->paused_regions[r];
            unsigned missing = families(region->escaping) & ~region->function->outcomes;
            if (missing)
                error(region->function->name, "'%s' can propagate an undeclared outcome, add '%s' to its result or handle it",
                      region->function->name->text, missing & PANIC ? "panic" : missing & ERROR ? "err" : "?");
        }
        if (f->resumable && f->resumable->started) f = f->resumable;
        if (!explicit_result(f) || (trial_generator(f) && !f->outcomes)) continue;
        unsigned builtin = i->reason_mask & ~(i->typed_return_mask & ~i->legacy_custom_mask);
        for (Reason code = P_OVERFLOW; code < R_ABSENT; ++code) {
            unsigned family = code < P_COUNT ? PANIC : ERROR;
            if (outcome_row_family_count(f->outcome_row, family) && (builtin & ~f->reason_mask & (1u << code)))
                error(f->name, "undeclared %s type %s", code < P_COUNT ? "panic" : "error", reason_name(code));
        }
        unsigned missing = i->outcomes & ~f->outcomes;
        if (missing) {
            const char *variant = missing & PANIC ? "panic" : missing & ERROR ? "err" : "?";
            error(f->name, "'%s' can propagate an undeclared outcome, add '%s' to its result or handle it",
                  f->name->text, variant);
        }
    }
}

/* All sibling jumps in a connected native component share the caller's
 * payload address and row-local tags. Keep the physical union separate
 * from each function's semantic result row. */
static unsigned tail_root(unsigned *parents, unsigned j) {
    while (parents[j] != j) {
        parents[j] = parents[parents[j]];
        j = parents[j];
    }
    return j;
}

static void prepare_typed_tail_rows(Program *p) {
    if (p->arch != ARCH_AMD64 || !p->has_typed_failures) return;
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) any |= i->tail_slots != 0;
    if (!any) return;
    unsigned count = p->instance_count, n = 0;
    unsigned *parents = allocate(count * sizeof(*parents));
    unsigned *ordinals = allocate(count * sizeof(*ordinals));
    OutcomeRow *rows = allocate(count * sizeof(*rows));
    bool *member = allocate(count * sizeof(*member));
    uint64_t *text_cells = allocate(count * sizeof(*text_cells));
    uint64_t *list_cells = allocate(count * sizeof(*list_cells));
    bool *collection = allocate(count * sizeof(*collection));
    unsigned *capacity = allocate(count * sizeof(*capacity));
    for (Instance *i = p->instances; i; i = i->next) {
        if (n >= count) fatal("invalid native tail component inventory");
        ordinals[n] = i->ordinal;
        parents[n] = n;
        i->ordinal = n++;
    }
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->tail == TAIL_CALL && !op->inactive) {
                unsigned a = i->ordinal, b = op->callee->ordinal;
                member[a] = member[b] = true;
                parents[tail_root(parents, a)] = tail_root(parents, b);
            }
    for (Instance *i = p->instances; i; i = i->next) {
        if (!member[i->ordinal]) continue;
        unsigned root = tail_root(parents, i->ordinal);
        OutcomeRow *row = rows + root;
        if ((unsigned)i->arguments + 1 > capacity[root]) capacity[root] = (unsigned)i->arguments + 1;
        collection[root]|=string(i->result) && !text_view_type(i->result);
        for (int j = 0; j < i->function->count && j < 64; ++j) {
            if (string(i->args[j]) && !text_view_type(i->args[j])) text_cells[root] |= UINT64_C(1) << j;
            if (native_outcome_scalar_list(i->args[j])) {
                list_cells[root]|=UINT64_C(1)<<j;
                collection[root]=true;
            }
        }
        OutcomeRow local = i->outcome_result.count ? i->outcome_result : i->function->outcome_row;
        for (size_t j = 0; j < local.count; ++j) {
            OutcomeAlternative item = local.items[j];
            uint16_t tag;
            if (!item.payload || outcome_row_tag(*row, item, &tag)) continue;
            if (outcome_row_family_count(*row, item.family) >= OUTCOME_LIMIT)
                error(i->function->name, "too many alternatives in native tail component");
            OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
            if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
            items[row->count] = item;
            *row = (OutcomeRow){items, row->count + 1};
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        unsigned root = tail_root(parents, i->ordinal);
        OutcomeRow *row = rows + root;
        if (member[i->ordinal] && row->count) {
            bool supported = i->arguments == i->function->count && i->results == 1 &&
                (i->result == VOID || i->result == NEVER || integer(unit_storage(i->result)) ||
                 floating(i->result) || unqualified(i->result) == BOOL ||
                 (collection[root] && string(i->result) && !text_view_type(i->result))) &&
                !i->pointers && (!(text_cells[root] || list_cells[root]) || !i->pin_slots) && !i->external_variant &&
                !i->exported && !i->entry_dispatch;
            // Worker handles from an earlier scope can still appear in
            // the lexical inventory. Flow proves that each is consumed
            // before a normal tail edge; no custom destroyer crosses
            // the exchange. Scalar packets use reserved AX/CX scratch,
            // so source-level pins cannot be clobbered while packing.
            for (Resource *r = i->resources; r; r = r->next)
                supported &= r->record->task || r->record->worker;
            for (int j = 0; j < i->function->count; ++j)
                supported &= integer(unit_storage(i->args[j])) || floating(i->args[j]) ||
                             unqualified(i->args[j]) == BOOL ||
                             (j < 64 && string(i->args[j]) && !text_view_type(i->args[j]) &&
                              !i->function->params[j].shape && (!collection[root] ||
                                 (!i->function->params[j].copy && (!i->text_access || i->text_access[j]==TEXT_READ)))) ||
                             (collection[root] && j<64 && native_outcome_scalar_list(i->args[j]) &&
                              !i->function->params[j].shape && !i->function->params[j].reference);
            if (!supported) unsupported(i->function->name, "native typed sibling tail requires native scalar, text or private scalar-list arguments");
            i->tail_outcomes = row;
            i->tail_text_cells = text_cells[root];
            i->tail_list_cells = list_cells[root];
            i->tail_collection_packet=collection[root];
            if (i->tail_collection_packet) p->has_native_managed_outcomes = true;
            i->tail_borrow_text_arguments=i->tail_take_list_arguments=0;
            if (collection[root]) for (int j=0;j<i->function->count && j<64;++j) {
                if (string(i->args[j])) i->tail_borrow_text_arguments|=UINT64_C(1)<<j;
                if (native_outcome_scalar_list(i->args[j])) i->tail_take_list_arguments|=UINT64_C(1)<<j;
            }
            if ((i->tail_text_cells || i->tail_list_cells) && i->tail_slots && i->tail_slots < capacity[root])
                i->tail_slots = (uint16_t)capacity[root];
        }
        i->ordinal = ordinals[i->ordinal];
    }
}

/* Dynamic targets can be shared by more than one interface table.
 * Every connected table component must agree on row-local tags and the
 * indirect payload ABI. Each target retains its own logical effect row. */
static void prepare_dispatch_outcome_rows(Program *p) {
    if (p->arch != ARCH_AMD64 || !p->has_typed_failures || (!p->dispatches && !p->cpu_dispatches)) return;
    unsigned count = p->instance_count, n = 0;
    unsigned *parents = allocate(count * sizeof(*parents));
    unsigned *ordinals = allocate(count * sizeof(*ordinals));
    OutcomeRow *rows = allocate(count * sizeof(*rows));
    bool *member = allocate(count * sizeof(*member));
    bool *cpu_member = allocate(count * sizeof(*cpu_member));
    for (Instance *i = p->instances; i; i = i->next) {
        if (n >= count) fatal("invalid dynamic outcome component inventory");
        ordinals[n] = i->ordinal;
        parents[n] = n;
        i->ordinal = n++;
        i->dispatch_outcomes = NULL;
        i->cpu_outcome_packet = false;
    }
    for (unsigned cpu = 0; cpu < 2; ++cpu)
    for (Dispatch *d = cpu ? p->cpu_dispatches : p->dispatches; d; d = d->next) {
        d->physical_outcomes = NULL;
        d->cpu_outcome_packet = false;
        if (!d->count) continue;
        bool typed = false;
        for (size_t j = 0; j < d->count; ++j) typed |= typed_outcome_body(d->targets[j]);
        if (cpu && typed) {
            d->cpu_outcome_packet = true;
            for (size_t j = 0; j < d->count; ++j) {
                Instance *target = d->targets[j];
                Type result = unit_storage(target->result);
                bool scalar = !target->function->receiver && !target->receiver_result && !target->pointers &&
                    target->arguments == target->function->count && target->results == 1 &&
                    (result == VOID || result == NEVER || integer(result) || floating(result) || unqualified(result) == BOOL);
                for (int k = 0; k < target->function->count; ++k) {
                    Type type = unit_storage(target->args[k]);
                    scalar &= !target->function->params[k].shape &&
                              (integer(type) || floating(type) || unqualified(type) == BOOL);
                }
                if (!scalar) unsupported(target->function->name, "CPU-selected typed outcomes require a native scalar packet");
                cpu_member[target->ordinal] = true;
                target->cpu_outcome_packet = true;
            }
        }
        unsigned root = d->targets[0]->ordinal;
        for (size_t j = 0; j < d->count; ++j) {
            unsigned target = d->targets[j]->ordinal;
            member[target] = true;
            parents[tail_root(parents, target)] = tail_root(parents, root);
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        if (!member[i->ordinal]) continue;
        OutcomeRow *row = rows + tail_root(parents, i->ordinal);
        OutcomeRow local = i->outcome_result.count ? i->outcome_result : i->function->outcome_row;
        for (size_t j = 0; j < local.count; ++j) {
            OutcomeAlternative item = local.items[j];
            uint16_t tag;
            if ((!item.payload && !cpu_member[i->ordinal]) || outcome_row_tag(*row, item, &tag)) continue;
            if (outcome_row_family_count(*row, item.family) >= OUTCOME_LIMIT)
                error(i->function->name, "too many alternatives in dynamic outcome component");
            OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
            if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
            items[row->count] = item;
            *row = (OutcomeRow){items, row->count + 1};
        }
    }
    for (unsigned cpu = 0; cpu < 2; ++cpu)
    for (Dispatch *d = cpu ? p->cpu_dispatches : p->dispatches; d; d = d->next) {
        if (!d->count) continue;
        OutcomeRow *row = rows + tail_root(parents, d->targets[0]->ordinal);
        OutcomeRow contract = d->contract->outcome_row;
        for (size_t j = 0; j < contract.count; ++j) {
            OutcomeAlternative item = contract.items[j];
            uint16_t tag;
            if ((!item.payload && !cpu) || outcome_row_tag(*row, item, &tag)) continue;
            if (outcome_row_family_count(*row, item.family) >= OUTCOME_LIMIT)
                error(d->contract->name, "too many alternatives in dynamic outcome component");
            OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
            if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
            items[row->count] = item;
            *row = (OutcomeRow){items, row->count + 1};
        }
    }
    for (unsigned cpu = 0; cpu < 2; ++cpu)
    for (Dispatch *d = cpu ? p->cpu_dispatches : p->dispatches; d; d = d->next) {
        if (!d->count) continue;
        OutcomeRow *row = rows + tail_root(parents, d->targets[0]->ordinal);
        if (typed_outcome_row(*row)) d->physical_outcomes = row;
    }
    for (Instance *i = p->instances; i; i = i->next) {
        OutcomeRow *row = rows + tail_root(parents, i->ordinal);
        if (member[i->ordinal] && typed_outcome_row(*row)) {
            if (i->tail_outcomes || i->thread_entry ||
                (!i->cpu_outcome_packet && (i->entry_dispatch || i->external_variant || i->exported)))
                unsupported(i->function->name, "dynamic native outcome row in a constrained entry");
            i->dispatch_outcomes = row;
        }
        i->ordinal = ordinals[i->ordinal];
    }
}

static unsigned diagnostic_row_stride(OutcomeRow row) {
    size_t bytes = 0;
    for (size_t j = 0; j < row.count; ++j) {
        Type type = row.items[j].payload;
        if (!type) continue;
        size_t n = native_diagnostic_bytes(native_outcome_payload_layout(type).bytes);
        if (n > bytes) bytes = n;
    }
    if (bytes > MAX_STACK - 15u) fatal("native diagnostic exceeds the stack ceiling");
    return (unsigned)((bytes + 15u) & ~(size_t)15u);
}

static unsigned diagnostic_worker_stride(Instance *worker) {
    unsigned size = diagnostic_row_stride(worker->outcome_result);
    if (typed_outcome_return(worker) && !size) size = diagnostic_row_stride(worker->function->outcome_row);
    if (worker->diagnostic_result_stride > size) size = worker->diagnostic_result_stride;
    if (worker->diagnostic_scope_stride > size) size = worker->diagnostic_scope_stride;
    return size;
}

static unsigned *diagnostic_cleanup_reasons(Program *program, unsigned *ordinals) {
    unsigned *reasons = allocate((program->instance_count + 1u) * sizeof(*reasons));
    unsigned index = 0;
    for (Instance *i = program->instances; i; i = i->next) {
        ordinals[index] = i->ordinal;
        i->ordinal = index++;
        reasons[i->ordinal] = i->reason_mask;
    }
    bool changed;
    size_t budget = 50000000;
    do {
        changed = false;
        for (Instance *i = program->instances; i; i = i->next) {
            unsigned mask = reasons[i->ordinal];
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->inactive || op->op == THREAD_START || op->op == TASK_SPAWN) continue;
                size_t n = target_count(op);
                if (n >= budget) error(op->token, "native cleanup outcome analysis limit reached");
                budget -= n + 1;
                for (size_t j = 0; j < n; ++j) {
                    unsigned incoming = reasons[target_at(op, j)->ordinal];
                    if (joins_workers(op)) incoming &= ~PANIC_MASK;
                    mask |= incoming & ~op->handled;
                }
            }
            if (mask)
                for (Resource *r = i->resources; r; r = r->next)
                    if (r->cleanup) mask |= reasons[r->cleanup->ordinal];
            if (mask != reasons[i->ordinal]) {
                reasons[i->ordinal] = mask;
                changed = true;
            }
        }
    } while (changed);
    return reasons;
}

static bool select_native_thread_groups(Program *program) {
    bool any = false, changed;
    do {
        changed = false;
        for (Instance *i = program->instances; i; i = i->next)
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->op != GROUP_ENTER) continue;
                ThreadGroup *group = op->group;
                bool native = false;
                for (unsigned j = 0; j < group->count; ++j)
                    native |= thread_native_diagnostics(group->entries[j]);
                if (!native) continue;
                any = true;
                if (!group->diagnostic_stride) group->diagnostic_stride = 16;
                for (unsigned j = 0; j < group->count; ++j)
                    if (!group->entries[j]->native_thread_group) {
                        group->entries[j]->native_thread_group = true;
                        changed = true;
                    }
            }
    } while (changed);
    return any;
}

static void select_native_diagnostics(Program *program) {
    unsigned *ordinals = program->has_native_task_outcomes ? NULL :
        allocate((program->instance_count + 1u) * sizeof(*ordinals));
    unsigned *cleanup_reasons = ordinals ? diagnostic_cleanup_reasons(program, ordinals) : NULL;
    size_t budget = 50000000;
    bool changed;
    do {
        changed = false;
        for (unsigned cpu = 0; cpu < 2; ++cpu)
        for (Dispatch *d = cpu ? program->cpu_dispatches : program->dispatches; d; d = d->next) {
            if (!d->physical_outcomes) continue;
            unsigned size = d->diagnostic_stride;
            for (size_t j = 0; j < d->count; ++j)
                if (d->targets[j]->diagnostic_result_stride > size) size = d->targets[j]->diagnostic_result_stride;
            bool owned = false;
            if (program->has_owned_native_outcomes)
                for (size_t j = 0; j < d->physical_outcomes->count; ++j)
                    owned |= native_outcome_has_owned_fields(d->physical_outcomes->items[j].payload);
            if (owned) {
                unsigned row = diagnostic_row_stride(*d->physical_outcomes);
                if (row > size) size = row;
            }
            if (size > d->diagnostic_stride) { d->diagnostic_stride = size; changed = true; }
            for (size_t j = 0; j < d->count; ++j) {
                Instance *target = d->targets[j];
                if (!typed_outcome_return(target)) continue;
                if (target->diagnostic_stride < size) { target->diagnostic_stride = size; changed = true; }
                if (target->diagnostic_result_stride < size) { target->diagnostic_result_stride = size; changed = true; }
            }
        }
        for (Instance *i = program->instances; i; i = i->next) {
            unsigned own = diagnostic_row_stride(i->outcome_active);
            unsigned stride = i->diagnostic_stride, scope = i->diagnostic_scope_stride, outgoing = i->diagnostic_result_stride;
            bool can_secondary = outgoing != 0;
            if (i->native_cleanup_entry) {
                unsigned bytes = diagnostic_worker_stride(i);
                if (own > bytes) bytes = own;
                if (bytes > stride) stride = bytes;
            }
            if (program->has_owned_native_outcomes)
                for (size_t j = 0; j < i->outcome_active.count; ++j)
                    if (native_outcome_has_owned_fields(i->outcome_active.items[j].payload) && own > stride)
                        stride = own;
            if (has_pending_tasks(i)) {
                ThreadGroup *group = inherited_tasks(i);
                for (unsigned j = 0; j < group->count; ++j) {
                    if (!budget--) error(i->function->name, "native diagnostic analysis limit reached");
                    unsigned size = diagnostic_worker_stride(group->entries[j]);
                    if (size > scope) scope = size;
                }
            }
            for (Resource *r = i->resources; r; r = r->next)
                if (r->record->worker && thread_native_diagnostics(r->record->worker)) {
                    unsigned size = diagnostic_worker_stride(r->record->worker);
                    if (size < 16) size = 16;
                    if (size > r->diagnostic_stride) r->diagnostic_stride = size;
                    if (size > stride) stride = size;
                    if (own > stride) stride = own;
                    can_secondary = true;
                } else if (r->cleanup && (own || r->cleanup->diagnostic_result_stride) &&
                    (!cleanup_reasons || cleanup_reasons[r->cleanup->ordinal] || r->cleanup->native_cleanup_entry)) {
                    if (own > stride) stride = own;
                    if (r->cleanup->diagnostic_result_stride > stride) stride = r->cleanup->diagnostic_result_stride;
                    can_secondary = true;
                }
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->inactive && op->op != SCHED_CLOSE && op->op != SCHED_OPEN) continue;
                if (op->op == INVOKE || op->op == TASK_AWAIT || op->op == THREAD_JOIN || op->op == SCHED_CLOSE || op->op == SCHED_OPEN ||
                    ((op->op == GROUP_ENTER || op->op == GROUP_EXIT) && op->group->diagnostic_stride)) {
                    unsigned size = op->dispatch ? op->dispatch->diagnostic_stride : 0;
                    size_t targets = (op->op == SCHED_OPEN || op->op == GROUP_ENTER) ? op->group->count : target_count(op);
                    for (size_t j = 0; j < targets; ++j) {
                        if (!budget--) error(op->token, "native diagnostic analysis limit reached");
                        Instance *callee = (op->op == SCHED_OPEN || op->op == GROUP_ENTER) ? op->group->entries[j] : target_at(op, j);
                        unsigned n = op->op == INVOKE ? callee->diagnostic_result_stride : diagnostic_worker_stride(callee);
                        if (inline_call(op) && callee->diagnostic_stride > n) n = callee->diagnostic_stride;
                        if (n > size) size = n;
                        if (callee->diagnostic_result_stride ||
                            (op->op != INVOKE && callee->diagnostic_scope_stride)) can_secondary = true;
                    }
                    if (op->op == THREAD_JOIN && thread_native_diagnostics(op->callee) && size < 16) size = 16;
                    if ((op->op == SCHED_CLOSE || op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == GROUP_EXIT) && op->group->count) {
                        if (own > stride) stride = own;
                        if (own || size) can_secondary = true;
                    }
                    if ((op->op == SCHED_CLOSE || op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == GROUP_EXIT) && size > op->group->diagnostic_stride)
                        op->group->diagnostic_stride = size;
                    if (size) {
                        if (own > stride) stride = own;
                        if (size > stride) stride = size;
                        if (op->op == TASK_AWAIT || op->op == THREAD_JOIN) {
                            size_t result_bytes = (size_t)op->callee->results * WHOLE_SLOT_SIZE;
                            if (result_bytes > stride) stride = (unsigned)((result_bytes + 15u) & ~(size_t)15u);
                        }
                    }
                }
            }
            if ((can_secondary || typed_outcome_return(i)) && stride > outgoing) outgoing = stride;
            if (stride != i->diagnostic_stride || scope != i->diagnostic_scope_stride || outgoing != i->diagnostic_result_stride) {
                i->diagnostic_stride = stride;
                i->diagnostic_scope_stride = scope;
                i->diagnostic_result_stride = outgoing;
                changed = true;
            }
        }
    } while (changed);
    if (ordinals)
        for (Instance *i = program->instances; i; i = i->next) i->ordinal = ordinals[i->ordinal];
    for (Instance *i = program->instances; i; i = i->next) {
        if (i->diagnostic_stride && ((i->tail_slots && !i->tail_outcomes) ||
                                     (!i->cpu_outcome_packet && (i->exported || i->external_variant || i->entry_dispatch))))
            unsupported(i->function->name, "native diagnostic output in this constrained entry");
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == PAR_FOR && op->callee->diagnostic_result_stride)
                unsupported(op->token, "native typed diagnostic across OS thread entry");
            else if (i->diagnostic_stride && op->tail == TAIL_CALL && !i->tail_outcomes) unsupported(op->token, "native typed diagnostic across sibling tail transfer");
    }
}

static void prepare_outcome_layout(Program *program, Instance *i) {
    if (typed_outcome_body(i) && (i->thread_entry || (i->external_variant && !i->cpu_outcome_packet)))
        unsupported(i->function->name, "typed outcome in this target or constrained frame");
    if (program->arch != ARCH_AMD64) return;
    if (i->tail_outcomes || i->dispatch_outcomes) { i->outcome_register = false; return; }
    if (typed_outcome_return(i)) {
        Type result = unit_storage(i->result);
        bool scalar = result == VOID || result == NEVER || integer(result) || floating(result) || unqualified(result) == BOOL;
        OutcomePayload failure = {0, 1};
        bool plain = true;
        OutcomeRow row = i->outcome_result.count ? i->outcome_result : i->function->outcome_row;
        for (size_t j = 0; j < row.count; ++j) {
            OutcomeAlternative item = row.items[j];
            if (!item.payload) continue;
            bool packable = plain_outcome_payload(item.payload) ||
                (program->has_native_managed_outcomes && managed_outcome_payload(item.payload) && !native_outcome_has_owned_fields(item.payload));
            if (!packable || !outcome_payload_union(&failure, native_outcome_payload_layout(item.payload))) {
                plain = false;
                break;
            }
        }
        OutcomeLayout layout;
        i->outcome_register = scalar && plain && !i->legacy_custom_mask &&
            outcome_layout(native_outcome_payload_layout(result), failure, ERROR | PANIC, false, &layout) &&
            layout.bytes <= 16 && layout.payload_bytes <= 8;
    }
}

/* A joined text value that is immediately consumed by a single read
 * does not require a common owning representation. Split its native
 * home at each incoming edge and sink the read after the arm's binding
 * cleanup. Flow then schedules destruction separately on each edge.
 * Never cross an executable operation or duplicate a shared result. */
static bool join_slot_in(int slot, int first, int count) {
    return first > 0 && slot >= first && slot - first < count;
}

static bool split_text_print_join(Program *program, Instance *i, Instruction *print, size_t *budget) {
    int slot = print->a;
    if (slot <= i->arguments || !string((Type)print->imm) || text_view_type((Type)print->imm) ||
        (print->imm & END_PRINT) || print->b || print->c || print->dst ||
        print->pins || print->resource || print->inactive || print->test_copy) return false;
    Instruction *before = NULL, *join = NULL, *prior = NULL, *at = NULL;
    for (Instruction *op = i->first; op && op != print; op = op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->op == LABEL) { join = op; prior = before; }
        else if (op->op != CONSTANT && op->op != TEXT && op->op != TEXT16) join = NULL;
        else if (op->target || op->reasons || op->pins || op->resource || op->inactive) join = NULL;
        before = op;
    }
    if (!join || !prior || !before || prior->op != JUMP || prior->target != join->target ||
        loop_directive(join->target) || join->target->detached || join->target->resume) return false;
    struct ArmRead { Instruction *store, *end; } arms[MAX_ARGS];
    unsigned count = 0, incoming = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!*budget) return false;
        --*budget;
        if (op == print) { at = op; continue; }
        if (op->op == JUMP && op->target == join->target) ++incoming;
        else if (op->op != LABEL && op->target == join->target) return false;
        if (op->op == LABEL || op->op == JUMP || op->op == IF_TAG || op->op == IF_REASON ||
            op->op == PROPAGATE) continue;
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (join_slot_in(slot, op->a, instruction_input_slots(op)) ||
            join_slot_in(slot, op->b, bn) || join_slot_in(slot, op->c, cn)) return false;
        if (!join_slot_in(slot, op->dst, instruction_output_slots(op))) continue;
        if (at || count == MAX_ARGS || op->dst != slot || instruction_output_slots(op) != 1 ||
            op->target || op->reasons || op->resource || op->pins || op->inactive ||
            op->profile != print->profile ||
            !((op->op == COPY && string((Type)op->imm)) || op->op == TEXT || op->op == TEXT16)) return false;
        Instruction *end = op;
        while (end->next && end->next->op == END_BINDING && !end->next->target &&
               !end->next->reasons && !end->next->pins && !end->next->resource) end = end->next;
        if (!end->next || end->next->op != JUMP || end->next->target != join->target ||
            end->next->profile != print->profile) return false;
        for (unsigned j = 0; j < count; ++j) if (arms[j].end == end) return false;
        arms[count++] = (struct ArmRead){op, end};
    }
    if (count < 2 || count != incoming || !at || i->slots > MAX_SLOTS - (int)count + 1) return false;
    // The original observed instruction is kept as the first edge read;
    // duplicate counters in test mode refer to that same source probe.
    before->next = print->next;
    if (i->last == print) i->last = before;
    Instruction original = *print;
    for (unsigned j = 0; j < count; ++j) {
        int local = j ? i->slots++ : slot;
        Instruction *read = j ? allocate(sizeof(*read)) : print;
        *read = original;
        read->a = local;
        if (j && program->testing) { read->test_copy = true; read->test_origin = print; }
        arms[j].store->dst = local;
        read->next = arms[j].end->next;
        arms[j].end->next = read;
    }
    return true;
}

/* Sink an independent allocating text read through a closed match join.
 * The consumer may have a short straight-line preparation (binding
 * metadata, single-word copies and literals). Clone those private homes
 * on each incoming edge; only the fresh owning result joins afterwards.
 * No allocation or observable effect other than the original consumer
 * is duplicated along an executed path. */
static bool split_text_allocating_join(Program *p, Instance *i, Instruction *sink, size_t *budget) {
    bool joined = sink->op == TEXT_JOIN && !(sink->imm & ~(uint64_t)(TEXT_PARTS | WIDE_TEXT)) && !sink->b && !sink->c;
    bool concat = sink->op == CONCAT && !(sink->imm & ~(uint64_t)WIDE_TEXT) && !sink->c;
    if ((!joined && !concat) || !sink->dst || sink->dst <= i->arguments ||
        sink->target || sink->pins || sink->resource || sink->inactive || sink->test_copy) return false;
    Instruction *join = NULL, *prior = NULL, *previous = NULL;
    for (Instruction *op = i->first; op && op != sink; op = op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->op == LABEL) { join = op; prior = previous; }
        previous = op;
    }
    if (!join || !prior || prior->op != JUMP || prior->target != join->target ||
        loop_directive(join->target) || join->target->detached || join->target->resume) return false;
    struct Edge { Instruction *store, *end; } edges[MAX_ARGS];
    unsigned n = 0;
    int slot = 0;
    Instruction *store = NULL, *end = NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->op == JUMP && op->target == join->target) {
            if (!store || !end || end->next != op || n == MAX_ARGS ||
                store->dst <= i->arguments || store->dst == sink->dst ||
                (slot && store->dst != slot) || store->profile != sink->profile ||
                op->profile != sink->profile) return false;
            slot = store->dst;
            edges[n++] = (struct Edge){store, end};
        } else if (op->op != LABEL && op->target == join->target) return false;
        if (op->op == END_BINDING && store && end && end->next == op &&
            !op->target && !op->reasons && !op->pins && !op->resource) { end = op; continue; }
        if (((op->op == COPY && string((Type)op->imm) && !text_view_type((Type)op->imm)) ||
             op->op == TEXT || op->op == TEXT16) && !op->target && !op->reasons &&
            !op->resource && !op->pins && !op->inactive && instruction_output_slots(op) == 1) store = end = op;
        else store = end = NULL;
    }
    if (n < 2) return false;
    // Limit this transaction to a small, straight-line preparation. The
    // source expressions in the match arms remain completely untouched.
    Instruction *suffix[64], *ends[64];
    unsigned length = 0, deaths = 0;
    size_t slots = (size_t)i->slots;
    if (slots > *budget) return false;
    *budget -= slots;
    bool *local = allocate(slots), *derived = allocate(slots);
    local[slot] = derived[slot] = true;
    int ids[64] = {slot};
    unsigned locals = 1;
    int low = slot, high = slot;
    for (Instruction *op = join->next; op && op != sink; op = op->next) {
        if (length == 63 || !*budget) return false;
        --*budget;
        if (op->target || op->reasons || op->resource || op->pins || op->inactive || op->test_copy ||
            op->profile != sink->profile || op->b || op->c) return false;
        if (op->op == READ_BINDING || op->op == WRITE_BINDING) {
            if (op->op == WRITE_BINDING && (op->dst <= 0 || op->dst >= i->slots || !local[op->dst])) return false;
            suffix[length++] = op;
            continue;
        }
        if (op->op != COPY && op->op != TEXT && op->op != TEXT16 && op->op != CONSTANT) return false;
        if (op->op == COPY && instruction_output_slots(op) != 1) return false;
        if (op->dst <= i->arguments || op->dst >= i->slots || op->dst == sink->dst || local[op->dst]) return false;
        if (locals == 64) return false;
        local[op->dst] = true;
        ids[locals++] = op->dst;
        derived[op->dst] = op->op == COPY && op->a && derived[op->a];
        if (op->dst < low) low = op->dst;
        if (op->dst > high) high = op->dst;
        suffix[length++] = op;
    }
    if (!length || suffix[length-1]->next != sink) return false;
    suffix[length++] = sink;
    bool uses_join = false;
    unsigned inputs = joined ? (unsigned)(sink->imm & TEXT_PARTS) : 1;
    if (!inputs || sink->a <= 0 || inputs > (unsigned)(i->slots - sink->a)) return false;
    for (unsigned j = 0; j < inputs; ++j) {
        int input = sink->a + (int)j;
        uses_join |= derived[input];
        // A remapped packet must remain contiguous. External inputs
        // can be read by scalar CONCAT, or copied into a private packet.
        if (joined && !local[input]) return false;
    }
    if (!joined) {
        if (sink->b <= 0 || sink->b >= i->slots) return false;
        uses_join |= derived[sink->b];
    }
    if (!uses_join) return false;
    bool after = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!*budget) return false;
        --*budget;
        if (op == join) { op = sink; after = true; continue; }
        if (op->op == IF_TAG || op->op == IF_REASON || op->op == LABEL || op->op == JUMP || op->op == PROPAGATE) continue;
        bool arm = false;
        for (unsigned j = 0; j < n; ++j) if (edges[j].store == op) arm = true;
        int out = instruction_output_slots(op), in = instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (after && op->op == END_BINDING && op->dst > 0 && local[op->dst] &&
            !op->target && !op->reasons && !op->pins && !op->resource && deaths < 64) { ends[deaths++] = op; continue; }
        if (locals > *budget) return false;
        *budget -= locals;
        for (unsigned k = 0; k < locals; ++k) {
            int j = ids[k];
            if ((join_slot_in(j, op->dst, out) && !(arm && j == slot)) ||
                join_slot_in(j, op->a, in) || join_slot_in(j, op->b, bn) || join_slot_in(j, op->c, cn)) return false;
        }
    }
    int width = high - low + 1;
    if (width > (MAX_SLOTS - i->slots) / (int)(n-1)) return false;
    // Remove the original suffix and ending metadata, then place one
    // copy after each arm's existing binding cleanup and before its jump.
    join->next = sink->next;
    if (i->last == sink) i->last = join;
    for (unsigned j = 0; j < deaths; ++j) {
        Instruction **link = &i->first, *before = NULL;
        while (*link && *link != ends[j]) { before = *link; link = &(*link)->next; }
        if (!*link) fatal("missing joined text binding end");
        *link = ends[j]->next;
        if (i->last == ends[j]) i->last = before;
    }
    Instruction originals[64];
    for (unsigned j = 0; j < length; ++j) originals[j] = *suffix[j];
    for (unsigned k = 0; k < n; ++k) {
        int shift = k ? i->slots - low : 0;
        if (k) i->slots += width;
        Instruction *at = edges[k].end, *jump = at->next;
        edges[k].store->dst += shift;
        for (unsigned j = 0; j < length; ++j) {
            Instruction *copy = k ? allocate(sizeof(*copy)) : suffix[j];
            *copy = originals[j];
            if (copy->dst && copy->dst < (int)slots && local[copy->dst]) copy->dst += shift;
            if (copy->a && copy->a < (int)slots && local[copy->a]) copy->a += shift;
            if (copy->b && copy->b < (int)slots && local[copy->b]) copy->b += shift;
            if (k && p->testing && copy->op != READ_BINDING && copy->op != WRITE_BINDING) {
                copy->test_copy = true;
                copy->test_origin = suffix[j];
            }
            at->next = copy; at = copy;
        }
        for (unsigned j = 0; j < deaths; ++j) {
            Instruction *copy = k ? allocate(sizeof(*copy)) : ends[j];
            *copy = *ends[j];
            if (k) copy->dst += shift;
            at->next = copy; at = copy;
        }
        at->next = jump;
    }
    return true;
}

static void split_native_text_joins(Program *p, Instance *i) {
    if (p->arch != ARCH_AMD64 || !p->has_native_managed_outcomes || i->resources ||
        i->needs_cleanup || i->pointers || i->directives || i->pin_slots || i->has_handlers) return;
    size_t budget = 5000000;
    for (Instruction *op = i->first; op && budget;) {
        Instruction *next = op->next;
        if (op->op == PRINT) split_text_print_join(p, i, op, &budget);
        else if (op->op == TEXT_JOIN || op->op == CONCAT) split_text_allocating_join(p, i, op, &budget);
        op = next;
    }
}

/* Specialize a local text binding's continuation by its statically
 * established storage origin. The two control-flow lanes share all
 * unrelated slots; a cross-lane edge is the existing assignment's
 * continuation, not a runtime ownership test. Flow runs afterwards and
 * schedules each lane's destruction using ordinary native owner homes. */
enum { ORIGIN_MIXED = OUTCOME_TEXT_STATIC | OUTCOME_TEXT_OWNED };

typedef struct {
    Instruction *original, *node[2];
    Label *entry[2];
    size_t target;
    unsigned next_state[2];
    bool reachable[2];
} TextStateNode;

static bool state_copy_leaf(Instruction *op, int field) {
    if (op->op != COPY || op->target || op->reasons || op->b || op->c) return false;
    Type t = (Type)op->imm;
    if (string(t)) return field == 0 && !text_view_type(t);
    Record *r = record(t);
    return r && field >= 0 && field < r->slots && string(r->flat[field]) && !text_view_type(r->flat[field]);
}

static bool state_fallthrough(Instruction *op) {
    return op->op != JUMP && op->op != FAIL && op->op != PROPAGATE && op->op != FINISH &&
           !(op->op == INVOKE && op->imm == NEVER);
}

static bool state_metadata(Opcode op) {
    return op == READ_BINDING || op == WRITE_BINDING || op == END_BINDING || op == MOVE_BINDING || op == MUTATE_BINDING;
}

static bool state_reads(Instruction *op, int slot) {
    if (op->op == IF_TAG || op->op == IF_REASON || op->op == LABEL || op->op == COV_MATCH) return false;
    if (state_metadata(op->op)) return op->a == slot || op->dst == slot;
    int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
             op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
    int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
    return join_slot_in(slot, op->a, instruction_input_slots(op)) || join_slot_in(slot, op->b, bn) ||
           join_slot_in(slot, op->c, cn);
}

static bool state_defines(Instruction *op, int slot) {
    return !state_metadata(op->op) && op->op != IF_TAG && op->op != IF_REASON && op->op != LABEL &&
           op->op != COV_MATCH && join_slot_in(slot, op->dst, instruction_output_slots(op));
}

static bool native_owner_alias_type(Type type) {
    return native_outcome_scalar_list(type) || (string(type) && !text_view_type(type));
}

static bool native_alias_read(Instruction *op, int alias) {
    return op->a == alias && !op->b && !op->c && instruction_input_slots(op) == 1 &&
        ((op->op == LENGTH && op->dst != alias) ||
         ((op->op == PRINT || (op->op == CLONE && !op->contract && op->dst != alias)) &&
          native_owner_alias_type(instruction_type(op->imm))));
}

/* A print argument or explicit snapshot source is a read, not an owning
 * assignment. The parser stages arguments before emitting the reads. A
 * temporary managed alias need not retain the backing allocation
 * merely because an earlier argument or a clone allocation can fail.
 * Elide the staging cell when all uses read the statically live owner.
 * A straight-line formation/read interval cannot be entered by a jump;
 * failure may leave it early, but must never consume the empty alias. */
static void collapse_native_read_aliases(Program *p, Instance *i) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || i->pointers ||
        i->pin_slots || i->resources || i->needs_cleanup || i->external_variant) return;
    size_t budget = 5000000;
    for (Instruction **link = &i->first; *link && budget;) {
        Instruction *copy = *link;
        if (copy->op != COPY || !native_owner_alias_type((Type)copy->imm) || copy->native ||
            copy->target || copy->reasons || copy->pins || copy->resource || copy->inactive ||
            copy->b || copy->c || copy->a == copy->dst || copy->dst <= i->arguments || !copy->a ||
            (copy->next && copy->next->op == DROP && copy->next->dst == copy->a)) {
            link = &copy->next;
            continue;
        }
        int source = copy->a, alias = copy->dst;
        bool formed = false, read = false, ended = false, valid = true;
        Instruction *last_read = NULL;
        // Identify the one staging generation, not a source-level name.
        for (Instruction *op = i->first; op; op = op->next) {
            if (!budget) { valid = false; break; }
            --budget;
            if (op == copy) { formed = true; continue; }
            if (op->op == DROP && op->dst == alias) {
                if (!formed || !read || op->target || op->reasons || op->pins || op->resource) { valid = false; break; }
                ended = true;
                continue;
            }
            if (!state_reads(op, alias) && !state_defines(op, alias)) continue;
            if (!formed || ended || !native_alias_read(op, alias) ||
                op->pins || op->resource || op->inactive) {
                valid = false; break;
            }
            read = true;
            last_read = op;
        }
        if (!valid || !read || !ended) { link = &copy->next; continue; }
        for (Instruction *op = copy->next; op; op = op->next) {
            if (!budget) { valid = false; break; }
            --budget;
            if (op->op == LABEL || op->op == JUMP || op->op == IF_TAG || op->op == IF_REASON ||
                op->op == IF_TRUE || op->op == IF_FALSE || op->op == IF_COMPARE || op->tail ||
                (op->target && op->op != PRINT && !native_alias_read(op, alias)) || op->resource || op->pins || op->profile != copy->profile ||
                state_reads(op, source) || state_defines(op, source) || (op->op == DROP && op->dst == source)) {
                valid = false; break;
            }
            if (op == last_read) break;
        }
        if (!valid) { link = &copy->next; continue; }
        *link = copy->next;
        Instruction *last = NULL;
        for (Instruction **at = &i->first; *at;) {
            Instruction *op = *at;
            if (op->op == DROP && op->dst == alias) { *at = op->next; continue; }
            if (native_alias_read(op, alias)) op->a = source;
            last = op;
            at = &op->next;
        }
        i->last = last;
    }
}

/* A staged read can outlive a chain of ordinary last-use transfers.
 * In particular, an earlier print operand and a later scalar-returning
 * call may consume the same list generation. The call must not mutate,
 * escape or consume that argument; prove the actual body rather than
 * relying on the absence of a copy annotation. */
static bool linear_list_read(Instruction *op, int slot) {
    if (native_alias_read(op, slot)) return true;
    if (op->a != slot || op->b == slot || op->c == slot || op->dst == slot ||
        !native_outcome_scalar_list(instruction_type(op->imm)) || op->contract || path_indices(op)) return false;
    return op->op == GET || op->op == CHECK_INDEX || op->op == PREFETCH ||
           op->op == REDUCE || op->op == FIND || op->op == COUNT;
}

static bool linear_list_read_call(Instruction *call, int slot, Type type, size_t *budget) {
    if (call->op != INVOKE || !call->callee || call->dispatch || call->receiver || call->tail ||
        call->pins || call->resource || call->target || call->inactive || !call->a) return false;
    Instance *fn = call->callee;
    Function *f = fn->function;
    Type result = unqualified(fn->result);
    int argument = slot - call->a;
    if (fn->arguments != f->count || argument < 0 || argument >= f->count ||
        fn->args[argument] != type || fn->pointers || fn->resources || fn->needs_cleanup ||
        fn->has_handlers || fn->external_imports || fn->external_variant || fn->recursive ||
        f->captures || f->receiver || f->parallel || f->params[argument].copy ||
        f->params[argument].reference || f->params[argument].captured ||
        f->params[argument].shape || f->params[argument].rest ||
        !(integer(result) || floating(result) || result == BOOL || result == VOID) ||
        !fn->first || fn->slots > 512) return false;
    for (int j=0;j<f->count;++j) {
        if (j == argument) continue;
        Type other=unqualified(fn->args[j]);
        if (!(integer(other) || floating(other) || other == BOOL) ||
            f->params[j].reference || f->params[j].captured || f->params[j].rest || value_slots(other) != 1)
            return false;
    }
    bool *aliases = allocate((size_t)fn->slots);
    aliases[argument+1] = true;
    bool changed;
    do {
        changed = false;
        for (Instruction *op=fn->first;op;op=op->next) {
            if (!*budget) return false;
            --*budget;
            if (op->op == COPY && (Type)op->imm == type &&
                op->a > 0 && op->a < fn->slots && aliases[op->a] &&
                op->dst > 0 && op->dst < fn->slots && !aliases[op->dst]) {
                aliases[op->dst] = true;
                changed = true;
            }
        }
    } while (changed);
    for (Instruction *op=fn->first;op;op=op->next) {
        if ((size_t)fn->slots > *budget) return false;
        *budget -= (size_t)fn->slots;
        for (int j=1;j<fn->slots;++j) {
            if (!aliases[j]) continue;
            if ((op->op == DROP || op->op == END_BINDING || op->op == READ_BINDING) &&
                (op->dst == j || op->a == j)) continue;
            if (!state_reads(op,j) && !state_defines(op,j)) continue;
            if (op->op == COPY && (Type)op->imm == type && !op->b && !op->c &&
                !op->resource && !op->pins && !op->target && !op->reasons &&
                op->a > 0 && op->a < fn->slots && aliases[op->a] &&
                op->dst > 0 && op->dst < fn->slots && aliases[op->dst]) continue;
            if (linear_list_read(op,j) && !state_defines(op,j)) continue;
            return false;
        }
    }
    return true;
}

typedef struct { Instruction *read; int source; } DeferredListRead;

/* Move the unique owner along its existing sole-transfer chain; do not
 * also construct a retained earlier read. When the active owner dies,
 * commit it to that earlier alias, which is still logically live. No
 * owner data or selector is added at runtime. Normal and exceptional
 * paths cannot enter the interval; failed operations propagate with one
 * live owner in the same automatic cleanup frame. */
static bool close_linear_list_transfer(Instance *i, Instruction **link, size_t *budget) {
    Instruction *copy=*link;
    if (copy->op != COPY || !native_outcome_scalar_list((Type)copy->imm) || copy->native ||
        copy->target || copy->resource || copy->pins || copy->reasons || copy->inactive ||
        copy->b || copy->c || copy->a <= i->arguments || copy->dst <= i->arguments ||
        copy->a == copy->dst || !copy->next) return false;
    Type type=(Type)copy->imm;
    int alias=copy->dst, active=copy->a;
    for (Instruction *op=i->first;op && op!=copy;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (state_reads(op,alias) || state_defines(op,alias) || (op->op == DROP && op->dst == alias))
            return false;
    }
    DeferredListRead reads[64];
    unsigned used=0, moves=0;
    for (Instruction **at=&copy->next;*at;) {
        Instruction *op=*at;
        if (!*budget) return false;
        --*budget;
        if (op->target || op->inactive || op->resource || op->pins || op->tail ||
            op->profile != copy->profile || op->op == LABEL || op->op == JUMP ||
            op->op == IF_TAG || op->op == IF_REASON || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == IF_CPU || op->op == FINISH ||
            op->op == FAIL || op->op == PROPAGATE || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == THREAD_START || op->op == TASK_SPAWN || op->op == TASK_AWAIT ||
            op->op == PAR_FOR || op->op == GROUP_ENTER || op->op == SCHED_OPEN) return false;
        // Other aliases of the generation may exist outside the pair.
        // Do not cross any operation that could mutate such an alias.
        switch (op->op) {
        case COPY: case DROP: case CONSTANT: case TEXT: case TEXT16: case CONVERT:
        case MATH: case COMPARE: case PRINT: case LENGTH: case CLONE:
        case GET: case CHECK_INDEX: case PREFETCH: case REDUCE: case FIND: case COUNT:
        case INVOKE: break;
        default: return false;
        }
        if (op->op == INVOKE && !linear_list_read_call(op,active,type,budget)) return false;
        if (op->op == DROP && op->dst == active) {
            if (!moves || op->reasons) return false;
            // The original alias now receives the existing owner and
            // subsequent uses of it are unchanged.
            Instruction *move=allocate(sizeof(*move));
            *move=*copy;
            move->a=active;
            move->token=op->token;
            move->next=op;
            *at=move;
            *link=copy->next;
            for (unsigned j=0;j<used;++j) reads[j].read->a=reads[j].source;
            return true;
        }
        if (op->op == COPY && (Type)op->imm == type && op->a == active &&
            op->dst > i->arguments && op->dst != active && op->dst != alias &&
            !op->b && !op->c && !op->native && !op->reasons &&
            op->next && op->next->op == DROP && op->next->dst == active &&
            !op->next->target && !op->next->pins && !op->next->resource && !op->next->reasons &&
            !op->next->inactive && op->next->profile == copy->profile) {
            active=op->dst;
            ++moves;
            at=&op->next->next;
            continue;
        }
        if (state_reads(op,alias) || state_defines(op,alias) || (op->op == DROP && op->dst == alias)) {
            if (used == 64 || !linear_list_read(op,alias) || state_defines(op,alias) ||
                state_reads(op,active) || state_defines(op,active)) return false;
            reads[used++] = (DeferredListRead){op,active};
        } else if (state_reads(op,active) || state_defines(op,active)) {
            if ((!linear_list_read(op,active) && op->op != INVOKE) ||
                state_defines(op,active)) return false;
        }
        at=&op->next;
    }
    return false;
}

static void close_linear_list_transfers(Program *p, Instance *i) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || i->pointers ||
        i->resources || i->needs_cleanup || i->pin_slots || i->external_variant || i->has_handlers ||
        i->recursive) return;
    size_t budget=250000;
    for (Instruction **at=&i->first;*at && budget;) {
        if (close_linear_list_transfer(i,at,&budget)) continue;
        at=&(*at)->next;
    }
}

/* A whole-string owner may have an earlier direct read and a later
 * immutable subview read through a temporary alias. Keep its single
 * header alive until the last lexical view endpoint, not a retained
 * header plus a borrowed span. The existing view layout proof still
 * chooses the physical pointer/count representation. */
typedef struct { int slot; Instruction *definition, *drop; } DeferredTextView;

static bool direct_text_view_read(Instruction *op, int slot) {
    return op->op == VIEW && op->a == slot && string(instruction_type(op->imm)) &&
           op->dst > 0 && op->dst != slot && op->b > 0 && !op->c &&
           op->b != slot && op->b+1 != slot && !op->contract;
}

static bool close_text_view_alias(Instance *i, Instruction **link, size_t *budget) {
    Instruction *copy=*link;
    if (copy->op != COPY || !string((Type)copy->imm) || text_view_type((Type)copy->imm) ||
        copy->native || copy->target || copy->reasons || copy->pins || copy->resource ||
        copy->inactive || copy->b || copy->c || copy->a <= i->arguments ||
        copy->dst <= i->arguments || copy->a==copy->dst) return false;
    int source=copy->a, alias=copy->dst;
    Instruction *source_drop=NULL,*alias_drop=NULL;
    Instruction *reads[64];
    DeferredTextView views[32];
    unsigned used=0,count=0;
    for (Instruction *op=i->first;op && op!=copy;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (state_reads(op,alias) || state_defines(op,alias)) return false;
    }
    for (Instruction *op=copy->next;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->target || op->inactive || op->resource || op->pins || op->tail ||
            op->profile != copy->profile) return false;
        // This interval may contain unrelated scalar work and reads,
        // but cannot mutate an allocation through any sibling alias.
        switch (op->op) {
        case COPY: case DROP: case CONSTANT: case TEXT: case TEXT16: case VIEW:
        case CONVERT: case MATH: case COMPARE: case PRINT: case LENGTH: case CLONE:
        case GET: case CHECK_INDEX: case FIND: case COUNT: break;
        default: return false;
        }
        if (op->op == DROP && op->dst == alias) {
            if (!count || !source_drop || op->reasons) return false;
            alias_drop=op;
            break;
        }
        if (op->op == DROP && op->dst == source) {
            if (source_drop || op->reasons) return false;
            source_drop=op;
            continue;
        }
        if (state_reads(op,source) || state_defines(op,source)) {
            if (source_drop || !native_alias_read(op,source) || state_defines(op,source)) return false;
        }
        bool view=direct_text_view_read(op,alias);
        if (state_reads(op,alias) || state_defines(op,alias)) {
            if (used == 64 || (!view && !native_alias_read(op,alias)) || state_defines(op,alias)) return false;
            reads[used++]=op;
        }
        for (unsigned j=0;j<count;++j) {
            DeferredTextView *v=&views[j];
            if (op->op == DROP && op->dst == v->slot) {
                if (v->drop || op->reasons) return false;
                v->drop=op;
            } else if (state_reads(op,v->slot) || state_defines(op,v->slot)) {
                if (v->drop || state_defines(op,v->slot) ||
                    (!native_alias_read(op,v->slot) && !direct_text_view_read(op,v->slot))) return false;
                view |= direct_text_view_read(op,v->slot);
            }
        }
        if (view) {
            if (count == 32 || op->dst <= i->arguments || op->dst == source || op->dst == alias) return false;
            views[count++]=(DeferredTextView){op->dst,op,NULL};
        }
    }
    if (!alias_drop) return false;
    // All derived spans must have one closed lexical generation and
    // die before the alias. In particular, a copy/return of a view or
    // a later reuse of its slot cannot escape this proof.
    for (unsigned j=0;j<count;++j) {
        DeferredTextView v=views[j];
        if (!v.drop) return false;
        bool inside=false;
        for (Instruction *op=i->first;op;op=op->next) {
            if (!*budget) return false;
            --*budget;
            if (op==v.definition) {inside=true;continue;}
            if (op==v.drop) {inside=false;continue;}
            if (!inside && (state_reads(op,v.slot) || state_defines(op,v.slot))) return false;
        }
    }
    bool ended=false;
    for (Instruction *op=i->first;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op==alias_drop) {ended=true;continue;}
        if (ended && (state_reads(op,alias) || state_defines(op,alias))) return false;
    }
    for (unsigned j=0;j<used;++j) reads[j]->a=source;
    *link=copy->next;
    Instruction **at=link;
    while (*at && *at!=source_drop) at=&(*at)->next;
    if (!*at) fatal("lost text view owner death");
    *at=source_drop->next;
    alias_drop->dst=source;
    return true;
}

static void close_text_view_aliases(Program *p, Instance *i) {
    if (p->arch!=ARCH_AMD64 || p->coverage || p->testing || i->pointers ||
        i->resources || i->needs_cleanup || i->pin_slots || i->has_handlers || i->external_variant ||
        i->recursive) return;
    size_t budget=250000;
    for (Instruction **at=&i->first;*at && budget;) {
        if (close_text_view_alias(i,at,&budget)) continue;
        at=&(*at)->next;
    }
}

/* Rebinding an already dead local piece-list slot need not join the
 * two backing-text generations into one physical layout group. Keep
 * the second unique array in its fresh producer home; redirect its
 * closed local reads and death there instead of moving it into the
 * older dead slot. This is ordinary last-use coalescing, with no new
 * storage, ownership metadata, or change to the source-level checks. */
static bool coalesce_piece_rebind(Instance *i, Instruction **link, size_t *budget) {
    Instruction *copy=*link,*drop=copy->next;
    if (copy->op!=COPY || !text_piece_result_type((Type)copy->imm) ||
        copy->a<=i->arguments || copy->dst<=i->arguments || copy->a==copy->dst ||
        copy->target || copy->reasons || copy->pins || copy->resource || copy->native || copy->inactive ||
        copy->b || copy->c || !drop || drop->op!=DROP || drop->dst!=copy->a ||
        drop->target || drop->reasons || drop->pins || drop->resource || drop->inactive ||
        drop->profile!=copy->profile) return false;
    int source=copy->a, old=copy->dst;
    Instruction *old_death=NULL,*producer=NULL;
    for (Instruction *op=i->first;op && op!=copy;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->op==DROP && op->dst==old) old_death=op;
        else if (state_reads(op,old) || state_defines(op,old)) old_death=NULL;
        if (state_defines(op,source)) {
            if (producer || op->op==DROP) return false;
            producer=op;
        }
    }
    if (!old_death || !producer || producer->op!=STRING_OP ||
        ((producer->imm&255)!=SPLIT && (producer->imm&255)!=LINES)) return false;
    Instruction *reads[64],*death=NULL;
    unsigned used=0;
    bool ended=false;
    for (Instruction *op=drop->next;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (state_reads(op,source) || state_defines(op,source)) return false;
        if (ended || (!state_reads(op,old) && !state_defines(op,old))) continue;
        if (op->op==DROP && op->dst==old && !op->target && !op->reasons &&
            !op->pins && !op->resource && !op->inactive && op->profile==copy->profile) {
            death=op;
            ended=true;
            continue;
        }
        if (used==64 || op->a!=old || state_defines(op,old) || instruction_input_slots(op)!=1 ||
            op->b==old || op->c==old || op->pins || op->resource || op->tail || op->inactive ||
            op->profile!=copy->profile || path_indices(op)) return false;
        bool read=op->op==LENGTH ||
            ((op->op==GET || op->op==CHECK_INDEX) && (instruction_type(op->imm)&LIST) &&
              string(element(instruction_type(op->imm)))) ||
            (op->op==STRING_OP && (op->imm&255)==JOIN);
        if (!read) return false;
        reads[used++]=op;
    }
    if (!death || !used) return false;
    *link=drop->next;
    for (unsigned j=0;j<used;++j) reads[j]->a=source;
    death->dst=source;
    return true;
}

static void coalesce_piece_rebinds(Program *p, Instance *i) {
    if (p->arch!=ARCH_AMD64 || p->coverage || p->testing || i->pointers ||
        i->resources || i->needs_cleanup || i->pin_slots || i->has_handlers ||
        i->external_variant || i->recursive) return;
    // No explicit entry into or exit from a producer/loan interval.
    // Failed operations exit the frame with its single current owner.
    for (Instruction *op=i->first;op;op=op->next)
        if (op->target || op->tail || op->pins || op->resource || op->inactive ||
            op->op==LABEL || op->op==JUMP || op->op==ENTER_SCOPE || op->op==EXIT_SCOPE ||
            op->op==THREAD_START || op->op==TASK_SPAWN)
            return;
    size_t budget=250000;
    for (Instruction **at=&i->first;*at && budget;) {
        if (coalesce_piece_rebind(i,at,&budget)) continue;
        at=&(*at)->next;
    }
}

/* A flattened concatenation reads a contiguous packet of headers.
 * Several fields may borrow the same original whole string. When the
 * last direct source read currently transfers the owner to a packet
 * field, retain the single original home until all packet fields have
 * been read instead. The allocation was already live through the join;
 * this is a statically proved last-use change, not an extra retention. */
static void close_join_argument_loans(Program *p, Instance *i) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || i->resources || i->needs_cleanup ||
        i->pointers || i->pin_slots || i->external_variant || i->has_handlers || i->tail_slots || i->tail_loop) return;
    size_t budget = 250000;
    for (Instruction *join=i->first;join && budget;join=join->next) {
        if (join->op != TEXT_JOIN || (join->imm & ~(uint64_t)(TEXT_PARTS | WIDE_TEXT)) || join->target || join->pins || join->resource ||
            join->inactive || !join->a || join->c) continue;
        unsigned parts=(unsigned)(join->imm & TEXT_PARTS);
        if (!parts || parts > 64 || (int)parts > i->slots-join->a) continue;
        Instruction *writers[64]={0};
        for (Instruction *op=i->first;op && budget;op=op->next) {
            --budget;
            if (op->op==DROP || op->op==LABEL || op->op==IF_TAG || op->op==IF_REASON) continue;
            int output=instruction_output_slots(op);
            for (unsigned j=0;j<parts;++j) if (join_slot_in(join->a+(int)j,op->dst,output)) {
                if (writers[j] || op->op!=COPY || op->dst!=join->a+(int)j || op->b || op->c ||
                    op->target || op->reasons || op->pins || op->resource || op->inactive || op->native ||
                    !string((Type)op->imm) || text_view_type((Type)op->imm) || op->a<=i->arguments)
                    writers[j]=join;
                else writers[j]=op;
            }
        }
        for (unsigned j=0;j<parts && budget;++j) {
            Instruction *copy=writers[j];
            if (!copy || copy==join) continue;
            int source=copy->a;
            if (source==join->dst || join_slot_in(source,join->a,(int)parts)) continue;
            uint64_t mask=0, formed=0, dropped=0;
            for (unsigned k=0;k<parts;++k)
                if (writers[k] && writers[k]!=join && writers[k]->a==source) mask |= UINT64_C(1)<<k;
            // Analyze the shared source once, independent of packet arity.
            if (!(mask & (mask-1)) || (unsigned)__builtin_ctzll(mask)!=j) continue;
            Instruction *old_drop=NULL,*last_drop=NULL,*last_writer=NULL;
            bool joined=false,valid=true;
            for (Instruction *op=i->first;op;op=op->next) {
                if (!budget) { valid=false; break; }
                --budget;
                if (op==join) {
                    if (formed!=mask || dropped || !old_drop) { valid=false; break; }
                    joined=true;
                    continue;
                }
                bool writes_part=false;
                for (uint64_t bits=mask;bits;bits&=bits-1) {
                    unsigned k=(unsigned)__builtin_ctzll(bits);
                    uint64_t bit=UINT64_C(1)<<k;
                    int slot=join->a+(int)k;
                    if (op==writers[k]) {
                        if (joined || old_drop || op->profile!=join->profile ||
                            text_width((Type)op->imm) != (join->imm&WIDE_TEXT?2:1)) valid=false;
                        formed|=bit;
                        writes_part=true;
                        last_writer=op;
                    } else if (op->op==DROP && op->dst==slot) {
                        if (!joined || !(formed&bit) || (dropped&bit) || op->target || op->reasons ||
                            op->pins || op->profile!=join->profile) valid=false;
                        dropped|=bit;
                        last_drop=op;
                    } else if (state_reads(op,slot) || state_defines(op,slot)) valid=false;
                }
                if (!valid) break;
                if (!joined && formed==mask && op->op==DROP && op->dst==source) {
                    if (old_drop || !last_writer || last_writer->next!=op || op->target || op->reasons ||
                        op->pins || op->resource || op->profile!=join->profile) { valid=false; break; }
                    old_drop=op;
                    continue;
                }
                if (formed && !old_drop && !joined && !writes_part &&
                    (state_reads(op,source) || state_defines(op,source) || (op->op==DROP && op->dst==source))) {
                    valid=false; break;
                }
                if (!old_drop || dropped==mask) continue;
                if (op->op==LABEL || op->op==JUMP || op->op==IF_TRUE || op->op==IF_FALSE ||
                    op->op==IF_COMPARE || op->op==IF_TAG || op->op==IF_REASON || op->tail ||
                    op->target || op->resource || op->pins || op->profile!=join->profile ||
                    state_reads(op,source) || state_defines(op,source) || !state_fallthrough(op)) { valid=false; break; }
            }
            if (!valid || !old_drop || !last_drop || dropped!=mask) continue;
            Instruction **link=&i->first;
            while (*link && *link!=old_drop) link=&(*link)->next;
            if (!*link) fatal("lost native join owner death");
            // This is a compile-time alternative: a selected native loan
            // needs the owner through the join. If layout selection declines
            // that loan, emission still uses the original last-use move
            // so the delayed source drop observes an empty owner.
            last_writer->native_join_deferred_move=true;
            *link=old_drop->next;
            old_drop->next=last_drop->next;
            last_drop->next=old_drop;
            if(i->last==last_drop) i->last=old_drop;
        }
    }
}

typedef struct {
    Instruction *op;
    size_t target;
    bool seen[2], transfer, discard, read_alias, rebind_source, rebind_alias, self_grow, grow_move, grow_drop;
} DeferredAliasNode;

static void deferred_alias_enqueue(DeferredAliasNode *nodes, size_t count, size_t at, unsigned pending,
                                   size_t *work, size_t *tail) {
    if (!at || at > count || nodes[at].seen[pending]) return;
    nodes[at].seen[pending] = true;
    work[(*tail)++] = 2 * at + pending;
}

/* An owning list or whole-text alias may be selected by control flow only
 * after one of its two names is dead. Keep a single physical owner
 * before the choice. A source death commits the move into the alias;
 * an alias death needs no native operation. Prove that every rewritten
 * death is reached exclusively with the deferred alias pending, and
 * that any earlier observation reads the one statically live owner.
 * Infallible rebinding is also a death of the previous generation.
 * A failed path can leave the single owner in its original frame home.
 * This proof is deliberately acyclic; loop-carried generations require
 * a separate backedge ownership proof. */
static bool defer_native_alias(Instance *i, Instruction *copy, size_t *budget) {
    int source = copy->a, alias = copy->dst;
    size_t count = 0, formation = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!*budget || ++count > 2048) return false;
        --*budget;
        if (op == copy) formation = count;
        if (op->op == LABEL) op->target->position = count;
        if (op->tail || op->pins || op->resource || op->inactive || op->dispatch ||
            op->op == ENTER_SCOPE || op->op == EXIT_SCOPE || op->op == ACQUIRE || op->op == PAR_FOR ||
            op->op == THREAD_START || op->op == TASK_SPAWN || op->op == TASK_AWAIT || op->op == SCHED_OPEN ||
            (op->op == LABEL && (loop_directive(op->target) || op->target->resume))) return false;
        if (!formation && (state_reads(op,alias) || state_defines(op,alias) ||
                           (op->op == DROP && op->dst == alias))) return false;
    }
    if (!formation) return false;
    DeferredAliasNode *nodes = allocate((count + 1) * sizeof(*nodes));
    size_t *work = allocate((2 * count + 2) * sizeof(*work));
    size_t pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        DeferredAliasNode *node = &nodes[++pc];
        node->op = op;
        if (op->target && op->op != LABEL) {
            node->target = op->target->position;
            if (node->target <= pc || node->target > count) return false;
        }
    }
    size_t head = 0, tail = 0;
    deferred_alias_enqueue(nodes, count, 1, 0, work, &tail);
    unsigned changes = 0;
    while (head < tail) {
        if (!*budget) return false;
        --*budget;
        size_t step = work[head++];
        unsigned pending = (unsigned)(step & 1), next = pending;
        pc = step / 2;
        DeferredAliasNode *node = &nodes[pc];
        Instruction *op = node->op;
        if (op == copy) {
            if (pending) return false;
            next = 1;
        } else if (pending) {
            if (op->op == DROP && (op->dst == source || op->dst == alias)) {
                if (op->target || op->reasons || op->profile != copy->profile) return false;
                node->transfer = op->dst == source;
                node->discard = op->dst == alias;
                ++changes;
                next = 0;
            } else if (op->op == COPY && (op->dst == source || op->dst == alias) &&
                       native_owner_alias_type((Type)op->imm) && (Type)op->imm == (Type)copy->imm &&
                       op->a != source && op->a != alias && op->a > 0 && !op->b && !op->c &&
                       !op->native && !op->reasons && !op->target && op->profile == copy->profile) {
                // The assignment replaces, rather than mutates, the old
                // logical value. The old owner follows the surviving name.
                node->rebind_source = op->dst == source;
                node->rebind_alias = op->dst == alias;
                ++changes;
                next = 0;
            } else if (op->op == TEXT_EXTEND && string((Type)copy->imm) &&
                       op->dst == op->a && ((op->dst == alias && op->b == source) ||
                                           (op->dst == source && op->b == alias)) &&
                       !(op->imm & ~(uint64_t)WIDE_TEXT) &&
                       text_width((Type)copy->imm) == (op->imm & WIDE_TEXT ? 2 : 1) &&
                       !op->c && !op->target && op->profile == copy->profile &&
                       op->next && op->next->op == DROP && op->next->dst == op->b &&
                       !op->next->target && !op->next->reasons && op->next->profile == copy->profile) {
                // The suffix is the old contents of the destination
                // itself, and the other name dies immediately. Resolve
                // the destination owner before the fallible growth;
                // the native self-extension kernel preserves the old
                // length and remaps its source on successful growth.
                node->self_grow = true;
                node->grow_move = op->dst == alias;
                ++changes;
                next = 0;
            } else if (native_alias_read(op, alias) && !state_defines(op, source) && !state_defines(op, alias)) {
                node->read_alias = true;
            } else if (native_alias_read(op, source) && !state_defines(op, alias) && !state_defines(op, source)) {
                // The original owner remains in source until the choice.
            } else if (state_reads(op, source) || state_defines(op, source) ||
                       state_reads(op, alias) || state_defines(op, alias)) return false;
        }
        if (state_fallthrough(op)) deferred_alias_enqueue(nodes, count, pc + 1, next, work, &tail);
        // A failing producer has not committed its normal definition.
        // The transformed COPY and deaths cannot fail; other states do
        // not change on their exceptional edges.
        if (node->target) deferred_alias_enqueue(nodes, count, node->target, pending, work, &tail);
    }
    if (!nodes[formation].seen[0] || !changes) return false;
    for (pc = 1; pc <= count; ++pc) {
        if ((nodes[pc].transfer || nodes[pc].discard || nodes[pc].read_alias ||
             nodes[pc].rebind_source || nodes[pc].rebind_alias || nodes[pc].self_grow) && nodes[pc].seen[0]) return false;
        if (nodes[pc].self_grow) nodes[pc+1].grow_drop = true;
    }
    Instruction **link = &i->first;
    Instruction *last = NULL;
    for (pc = 1; pc <= count; ++pc) {
        DeferredAliasNode *node = &nodes[pc];
        Instruction *op = node->op;
        if (*link != op) fatal("deferred owner alias instruction inventory changed");
        if (op == copy || node->discard || node->grow_drop) { *link = op->next; continue; }
        if (node->self_grow) {
            if (node->grow_move) {
                Instruction *move=allocate(sizeof(*move)), *drop=allocate(sizeof(*drop));
                *move=*copy;
                move->token=op->token;
                move->next=drop;
                *drop=(Instruction){.op=DROP,.dst=source,.token=op->token,.profile=op->profile,.next=op};
                *link=move;
            }
            op->b=op->dst;
        }
        if (node->transfer || node->rebind_source) {
            Instruction *move = allocate(sizeof(*move));
            *move = *copy;
            move->token = op->token;
            move->next = op;
            if (node->rebind_source) {
                Instruction *drop = allocate(sizeof(*drop));
                *drop = (Instruction){.op=DROP, .dst=source, .token=op->token, .profile=op->profile, .next=op};
                move->next = drop;
            }
            *link = move;
        }
        if (node->read_alias) op->a = source;
        last = op;
        link = &op->next;
    }
    i->last = last;
    return true;
}

static void defer_native_owner_aliases(Program *p, Instance *i) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || i->pointers || i->pin_slots ||
        i->resources || i->needs_cleanup || i->external_variant || i->recursive) return;
    // Bound repeated CFG scans and temporary analysis storage per body.
    size_t budget = 250000;
    for (Instruction **link = &i->first; *link && budget;) {
        Instruction *copy = *link;
        if (copy->op == COPY && native_owner_alias_type((Type)copy->imm) && !copy->native &&
            !copy->target && !copy->reasons && !copy->pins && !copy->resource && !copy->inactive &&
            !copy->b && !copy->c && copy->a > i->arguments && copy->dst > i->arguments && copy->a != copy->dst &&
            !(copy->next && copy->next->op == DROP && copy->next->dst == copy->a) &&
            defer_native_alias(i, copy, &budget)) continue;
        link = &copy->next;
    }
}

enum { LANE_TEXT_VIEW=1, LANE_TEXT_PIECES=2 };

/* Local immutable views and arrays of pieces follow their backing
 * source's statically selected continuation. Their representation
 * is not an owning state, so track them separately from whole headers.
 * Any escape or lifetime across a lane transition is rejected below. */
static unsigned lane_text_derivation(Instruction *op, unsigned source) {
    if (!op->a || !op->dst || instruction_output_slots(op)!=1 || op->contract || path_indices(op)) return 0;
    if (op->op==COPY && source && !op->b && !op->c && !op->target && !op->reasons) {
        if (source==LANE_TEXT_VIEW && string((Type)op->imm)) return LANE_TEXT_VIEW;
        if (source==LANE_TEXT_PIECES && text_piece_result_type((Type)op->imm)) return LANE_TEXT_PIECES;
    }
    if (op->op==VIEW && source!=LANE_TEXT_PIECES && string(instruction_type(op->imm)) && !op->c)
        return LANE_TEXT_VIEW;
    if (op->op==STRING_OP && source!=LANE_TEXT_PIECES && string((Type)(op->imm>>8))) {
        unsigned method=op->imm&255;
        if (method==SPLIT || method==LINES) return LANE_TEXT_PIECES;
        if (method>=STRIP && method<=RSTRIP) return LANE_TEXT_VIEW;
    }
    if (op->op==GET && source==LANE_TEXT_PIECES && (instruction_type(op->imm)&LIST) &&
        string(element(instruction_type(op->imm))) && !op->c) return LANE_TEXT_VIEW;
    return 0;
}

static void state_enqueue(TextStateNode *nodes, size_t count, size_t pc, unsigned state,
                          size_t *queue, size_t *tail) {
    if (!pc || pc > count || nodes[pc].reachable[state]) return;
    nodes[pc].reachable[state] = true;
    queue[(*tail)++] = 2 * pc + state;
}

/* One closed component is an independently rebound whole-string
 * binding plus transparent nonescaping aliases. Staged contiguous
 * text packets are remapped together, and every derived cell is
 * proved dead at each layout-changing assignment. Repeating this
 * transaction builds a bounded product of independent origins. */
static bool specialize_text_owner_states(Program *p, Instance *i) {
    if (p->arch != ARCH_AMD64 ||
        i->pointers || i->directives || i->pin_slots || i->has_handlers || i->external_imports ||
        i->external_variant || i->function->inlining == INLINE_CALL || i->recursive) return false;
    size_t count = 0, budget = 5000000;
    bool typed_catch = false, local_view=false;
    for (Instruction *op = i->first; op; op = op->next) {
        ++count;
        if (op->pins || op->tail || op->dispatch || op->contract || op->inactive ||
            op->receiver || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == GROUP_ENTER || op->op == SCHED_OPEN || op->op == PAR_FOR || op->op == TRIAL ||
            op->op == COV_SAMPLE || op->op == PROOF_SITE || op->op == PROOF_OLD || op->op == THREAD_START ||
            op->op == TASK_SPAWN || op->op == THREAD_JOIN || op->op == TASK_AWAIT || (op->op == LABEL && (loop_directive(op->target) || op->target->resume || op->imm)) ||
            (op->op == JUMP && op->imm) || (op->op == FAIL && typed_outcome_payload(op))) return false;
        typed_catch |= op->op == CATCH && managed_outcome_payload(typed_outcome_payload(op));
        local_view |= lane_text_derivation(op,0)!=0;
    }
    bool ordinary=!typed_catch;
    if (!count || count>2048 || (typed_catch && !p->has_native_managed_outcomes) ||
        (ordinary && (!local_view || p->coverage || p->testing || i->resources || i->needs_cleanup || count>256)))
        return false;
    size_t slots = (size_t)i->slots;
    uint8_t *modes = allocate(slots), *fixed = allocate(slots);
    TextStateNode *nodes = allocate((count + 1) * sizeof(*nodes));
    size_t pc = 0;
    for (int j = 1; j <= i->arguments; ++j) modes[j] = OUTCOME_TEXT_UNKNOWN;
    for (Instruction *op = i->first; op; op = op->next) {
        nodes[++pc].original = op;
        if (op->op == LABEL) op->target->position = pc;
        if (!op->dst || state_metadata(op->op) || op->op == DROP || op->op >= KEEP_ALIVE ||
            op->op == IF_TAG || op->op == IF_REASON) continue;
        if (op->dst >= i->slots) return false;
        int output = instruction_output_slots(op);
        if (output > i->slots - op->dst) return false;
        for (int j = 0; j < output; ++j) {
            if (state_copy_leaf(op, j)) continue;
            unsigned mode = OUTCOME_TEXT_UNKNOWN;
            if (!j && (op->op == TEXT || op->op == TEXT16 ||
                (op->op == CATCH && op->dst && !typed_outcome_payload(op) &&
                 p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS))) mode = OUTCOME_TEXT_STATIC;
            else if (!j && native_owned_text_source(op)) mode = OUTCOME_TEXT_OWNED;
            else if (op->op == CATCH && typed_outcome_payload(op)) {
                Record *r = record(typed_outcome_payload(op));
                if (r && j < r->slots && string(r->flat[j]) && !text_view_type(r->flat[j])) {
                    unsigned known = provisional_outcome_text_mode(r->type, op->outcome_variant, j);
                    if (known == OUTCOME_TEXT_STATIC || known == OUTCOME_TEXT_OWNED) mode = known;
                }
            }
            modes[op->dst+j] |= (uint8_t)mode;
            fixed[op->dst+j] |= (uint8_t)mode;
        }
    }
    for (pc = 1; pc <= count; ++pc) {
        Instruction *op = nodes[pc].original;
        if (op->target && op->op != LABEL) {
            nodes[pc].target = op->target->position;
            if (!nodes[pc].target || nodes[pc].target > count ||
                nodes[nodes[pc].target].original->op != LABEL) return false;
        }
    }
    bool changed;
    do {
        changed = false;
        for (pc = 1; pc <= count; ++pc) {
            if (!budget--) return false;
            Instruction *op = nodes[pc].original;
            if (op->op != COPY || !op->a || !op->dst) continue;
            int output = instruction_output_slots(op);
            if (op->a >= i->slots || output > i->slots - op->a || output > i->slots - op->dst) return false;
            for (int j = 0; j < output; ++j) if (state_copy_leaf(op, j)) {
                uint8_t next = modes[op->dst+j] | modes[op->a+j];
                changed |= modes[op->dst+j] != next;
                modes[op->dst+j] = next;
            }
        }
    } while (changed);
    // Unknown origins cannot be made native merely by merging them
    // with a known literal or owner definition.
    for (pc = 1; pc <= count; ++pc) {
        Instruction *op = nodes[pc].original;
        if (op->op != COPY || !op->a || !op->dst) continue;
        for (int j = 0; j < instruction_output_slots(op); ++j)
            if (state_copy_leaf(op, j) && !modes[op->a+j]) modes[op->dst+j] |= OUTCOME_TEXT_UNKNOWN;
    }
    do {
        changed = false;
        for (pc = 1; pc <= count; ++pc) {
            if (!budget--) return false;
            Instruction *op = nodes[pc].original;
            if (op->op != COPY || !op->a || !op->dst) continue;
            for (int j = 0; j < instruction_output_slots(op); ++j) if (state_copy_leaf(op, j) && (modes[op->a+j] & OUTCOME_TEXT_UNKNOWN)) {
                changed |= !(modes[op->dst+j] & OUTCOME_TEXT_UNKNOWN);
                modes[op->dst+j] |= OUTCOME_TEXT_UNKNOWN;
            }
        }
    } while (changed);
    int primary = 0, mapped = 0;
    int *map = allocate(slots * sizeof(*map)), ids[32];
    uint8_t *direct = allocate(slots);
    for (int slot = i->arguments + 1; slot < i->slots; ++slot) {
        if (modes[slot] != ORIGIN_MIXED) continue;
        unsigned direct_modes = fixed[slot];
        for (pc = 1; pc <= count; ++pc) {
            if (!budget--) return false;
            Instruction *op = nodes[pc].original;
            if (op->op == COPY && op->dst == slot && instruction_output_slots(op) == 1 && state_copy_leaf(op, 0)) {
                unsigned kind = modes[op->a];
                if (kind == OUTCOME_TEXT_STATIC || kind == OUTCOME_TEXT_OWNED) direct_modes |= kind;
            }
        }
        direct[slot] = (uint8_t)direct_modes;
        if (!primary && direct_modes == ORIGIN_MIXED) primary = slot;
    }
    if (!primary || i->slots >= MAX_SLOTS) return false;
    // Close the forward transparent-copy component of this origin.
    // Other independently rebound origins are left in their own slots
    // for a subsequent bounded product specialization.
    map[primary] = 1; ++mapped;
    uint8_t *derived=allocate(slots);
    unsigned derived_count=0;
    do {
        changed = false;
        for (pc = 1; pc <= count; ++pc) {
            if (!budget--) return false;
            Instruction *op = nodes[pc].original;
            if (!op->dst || !op->a || instruction_output_slots(op)!=1 ||
                !map[op->a] || map[op->dst]) continue;
            unsigned kind=lane_text_derivation(op,derived[op->a]);
            bool whole=op->op==COPY && state_copy_leaf(op,0) && !derived[op->a];
            if (!kind && !whole) continue;
            if ((whole && (modes[op->dst]!=ORIGIN_MIXED || direct[op->dst])) ||
                op->dst<=i->arguments || mapped==32 || i->slots+mapped>=MAX_SLOTS) return false;
            map[op->dst]=1; ++mapped;
            derived[op->dst]=(uint8_t)kind;
            derived_count+=kind!=0;
            changed=true;
        }
    } while (changed);
    if (ordinary && !derived_count) return false;
    // Keep an interpolation/join's staged packet contiguous in both
    // lanes. Nonmixed packet cells are private staging slots, not
    // additional ownership roots. Prove them dead at each transition.
    bool *packet = allocate(slots);
    for (pc = 1; pc <= count; ++pc) {
        Instruction *op = nodes[pc].original;
        if ((op->op != TEXT_JOIN && op->op != TEXT_FORMAT) || !op->a ||
            !native_owned_text_source(op)) continue;
        int input = instruction_input_slots(op);
        if (input < 1 || input > i->slots - op->a) return false;
        bool touched = false;
        for (int k = 0; k < input; ++k) touched |= map[op->a+k] != 0;
        if (!touched) continue;
        for (int k = 0; k < input; ++k) {
            int slot = op->a+k;
            if (map[slot]) continue;
            if (slot <= i->arguments || mapped == 32 || i->slots + mapped >= MAX_SLOTS) return false;
            map[slot] = 1; packet[slot] = true; ++mapped;
        }
    }
    int next_slot = i->slots, selected = 0;
    for (int slot = i->arguments+1; slot < i->slots; ++slot)
        if (map[slot]) { ids[selected++] = slot; map[slot] = next_slot++; }
    if (selected != mapped) fatal("invalid text continuation slot map");
    // Mark only caught static reasons flowing into this component.
    bool *reason_sources = allocate(slots);
    for (int k = 0; k < mapped; ++k)
        if (!packet[ids[k]]) reason_sources[ids[k]] = true;
    do {
        changed = false;
        for (pc = 1; pc <= count; ++pc) {
            if (!budget--) return false;
            Instruction *op = nodes[pc].original;
            if (op->op != COPY || !op->a || !op->dst) continue;
            for (int j = 0; j < instruction_output_slots(op); ++j)
                if (state_copy_leaf(op,j) && reason_sources[op->dst+j] && !reason_sources[op->a+j]) {
                    reason_sources[op->a+j] = true; changed = true;
                }
        }
    } while (changed);
    for (pc = 1; pc <= count; ++pc) {
        Instruction *op = nodes[pc].original;
        unsigned assignment = 0;
        if (state_defines(op, primary)) {
            if (op->dst != primary || op->reasons || op->target || instruction_output_slots(op) != 1) return false;
            if (op->op == COPY && state_copy_leaf(op, 0)) assignment = modes[op->a];
            else if (op->op == TEXT || op->op == TEXT16) assignment = OUTCOME_TEXT_STATIC;
            else return false;
            if (assignment != OUTCOME_TEXT_STATIC && assignment != OUTCOME_TEXT_OWNED &&
                (assignment != ORIGIN_MIXED || !map[op->a])) return false;
        }
        nodes[pc].next_state[0] = outcome_text_next_lane(0, assignment);
        nodes[pc].next_state[1] = outcome_text_next_lane(1, assignment);
        if (op->op == IF_TAG || op->op == IF_REASON || op->op == LABEL || op->op == COV_MATCH || state_metadata(op->op)) continue;
        for (int k = 0; k < mapped; ++k) {
            int j = ids[k];
            if (!budget--) return false;
            if (state_defines(op,j)) {
                if (op->dst!=j || instruction_output_slots(op)!=1) return false;
                if (j!=primary) {
                    if (derived[j]) {
                        if (!op->a || !map[op->a] || lane_text_derivation(op,derived[op->a])!=derived[j]) return false;
                    } else if (!state_copy_leaf(op,0) || (!packet[j] && !map[op->a])) return false;
                }
            }
            if (state_reads(op,j)) {
                // A derived cell must remain in this same closed lane.
                // Escape, unproved call, or a returned mixed value still
                // requires a separate continuation/lifetime proof.
                bool local_derivation=op->a==j && op->dst && map[op->dst] && derived[op->dst] &&
                                      lane_text_derivation(op,derived[j])==derived[op->dst];
                bool piece_join=derived[j]==LANE_TEXT_PIECES && op->a==j && op->op==STRING_OP &&
                                (op->imm&255)==JOIN;
                if (op->op==COPY && !state_copy_leaf(op,0) && !local_derivation) return false;
                if (op->op!=COPY && op->op!=PRINT && op->op!=LENGTH && op->op!=GET &&
                    op->op!=CHECK_INDEX && op->op!=COMPARE && op->op!=COUNT && op->op!=PARSE_INT &&
                    !native_owned_text_source(op) && !local_derivation && !piece_join) return false;
                int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                         op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
                int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
                bool contiguous = false;
                if ((op->op == TEXT_JOIN || op->op == TEXT_FORMAT) && op->a && native_owned_text_source(op)) {
                    contiguous = map[op->a] != 0;
                    for (int m = 1; contiguous && m < instruction_input_slots(op); ++m)
                        contiguous = map[op->a+m] == map[op->a]+m;
                }
                if ((join_slot_in(j,op->a,instruction_input_slots(op)) && !contiguous && (op->a != j || instruction_input_slots(op) != 1)) ||
                    (join_slot_in(j,op->b,bn) && (op->b != j || bn != 1)) ||
                    (join_slot_in(j,op->c,cn) && (op->c != j || cn != 1))) return false;
            }
        }
    }
    // A descendant's current representation cannot depend on the new
    // primary value if it was formed before that value was assigned.
    // A backwards liveness proof excludes exactly those transitions.
    for (int k = 0; k < mapped; ++k) {
        int slot = ids[k];
        if (slot == primary) continue;
        bool *live = allocate(count + 2);
        do {
            changed = false;
            for (pc = count; pc; --pc) {
                if (!budget--) return false;
                Instruction *op = nodes[pc].original;
                bool out = (state_fallthrough(op) && live[pc+1]) || (nodes[pc].target && live[nodes[pc].target]);
                bool in = state_reads(op, slot) || (!state_defines(op,slot) && out);
                if (in && !live[pc]) { live[pc] = true; changed = true; }
            }
        } while (changed);
        for (pc = 1; pc <= count; ++pc)
            if ((nodes[pc].next_state[0] != 0 || nodes[pc].next_state[1] != 1) && live[pc+1]) return false;
    }
    size_t *queue = allocate(2 * (count+1) * sizeof(*queue));
    size_t head = 0, tail = 0;
    state_enqueue(nodes,count,1,0,queue,&tail);
    while (head < tail) {
        size_t at = queue[head++];
        pc = at / 2;
        unsigned state = (unsigned)(at % 2);
        if (state_fallthrough(nodes[pc].original)) state_enqueue(nodes,count,pc+1,nodes[pc].next_state[state],queue,&tail);
        if (nodes[pc].target) state_enqueue(nodes,count,nodes[pc].target,state,queue,&tail);
    }
    // Resource identities remain tied to their original instruction.
    // A destroyer may consume its input before any mixed text exists,
    // but do not clone or relocate an acquisition or cleanup duty.
    for (pc = 1; pc <= count; ++pc) {
        Instruction *op = nodes[pc].original;
        if ((op->resource || op->op == ACQUIRE || op->op == CONSUME ||
             op->op == SAVE_DUTIES || op->op == UNWIND_DUTIES) && nodes[pc].reachable[1])
            return false;
    }
    if (!tail || tail > count * 2 || tail <= count/2 || (ordinary && tail>count+96)) return false;
    bool changed_lane = false;
    for (pc = 1; pc <= count; ++pc) changed_lane |= nodes[pc].reachable[1];
    if (!changed_lane) return false;
    // Commit only after the analysis above has closed. Preserve one
    // original instruction per source operation for diagnostics and
    // coverage, and let the other physical lane share its probes.
    Instruction *coverage_label = NULL;
    for (pc = 1; pc <= count; ++pc) {
        TextStateNode *n = nodes+pc;
        if (p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS && n->original->op == CATCH &&
            n->original->dst && !typed_outcome_payload(n->original) && reason_sources[n->original->dst])
            n->original->native_static_reason = true;
        if (n->original->op == LABEL && !coverage_label) coverage_label = n->original;
        bool kept = false;
        for (unsigned state = 0; state < 2; ++state) if (n->reachable[state]) {
            Instruction *node = kept ? allocate(sizeof(*node)) : n->original;
            if (kept) {
                *node = *n->original;
                if (p->testing) { node->test_copy = true; node->test_origin = n->original->test_copy ? n->original->test_origin : n->original; }
                for (OutcomeUse *use = i->outcome_uses; use; use = use->next) if (use->op == n->original) {
                    OutcomeUse *duplicate = allocate(sizeof(*duplicate));
                    *duplicate = *use; duplicate->op = node; duplicate->next = i->outcome_uses; i->outcome_uses = duplicate;
                    break;
                }
            }
            kept = true;
            n->node[state] = node;
            if (n->original->op == LABEL) {
                Label *label = allocate(sizeof(*label));
                *label = *n->original->target; label->position = 0; label->bound = false; label->incoming = false; label->failure_relay = NULL;
                n->entry[state] = label;
            }
        }
    }
    for (pc = 1; pc < count; ++pc)
        for (unsigned state = 0; state < 2; ++state) if (nodes[pc].reachable[state] &&
            nodes[pc].next_state[state] != state && state_fallthrough(nodes[pc].original)) {
            TextStateNode *to = nodes + pc + 1;
            unsigned lane = nodes[pc].next_state[state];
            if (!to->entry[lane]) { to->entry[lane] = allocate(sizeof(Label)); }
        }
    Instruction *first = NULL, *last = NULL;
    for (unsigned state = 0; state < 2; ++state) for (pc = 1; pc <= count; ++pc) {
        TextStateNode *n = nodes + pc;
        if (!n->reachable[state]) continue;
        Instruction *node = n->node[state];
        if (n->entry[state] && node->op != LABEL) {
            Instruction *label = allocate(sizeof(*label));
            *label = (Instruction){.op=LABEL,.target=n->entry[state],.token=node->token,.profile=node->profile};
            if (last) last->next = label; else first = label;
            last = label;
        }
        if (node->op == LABEL) node->target = n->entry[state];
        else if (n->target) node->target = nodes[n->target].entry[state];
        if (node->op != IF_TAG && node->op != IF_REASON && node->op != LABEL && node->op != COV_MATCH) {
            unsigned write_state = node->dst == primary && state_defines(node,primary) ? n->next_state[state] : state;
            if (node->dst > 0 && node->dst < (int)slots && map[node->dst] && write_state) node->dst = map[node->dst];
            if (state) {
                if (node->a > 0 && node->a < (int)slots && map[node->a]) node->a = map[node->a];
                if (node->b > 0 && node->b < (int)slots && map[node->b]) node->b = map[node->b];
                if (node->c > 0 && node->c < (int)slots && map[node->c]) node->c = map[node->c];
            }
        }
        if (last) last->next = node; else first = node;
        last = node;
        if (pc < count && state_fallthrough(node) && n->next_state[state] != state) {
            Instruction *jump = allocate(sizeof(*jump));
            *jump = (Instruction){.op=JUMP,.target=nodes[pc+1].entry[n->next_state[state]],.token=node->token,.profile=node->profile};
            if (p->testing && coverage_label) { jump->test_copy = true; jump->test_origin = coverage_label->test_copy ? coverage_label->test_origin : coverage_label; }
            last->next = jump; last = jump;
        }
    }
    if (!first || !last) fatal("empty specialized text owner component");
    last->next = NULL;
    i->first = first; i->last = last; i->slots += mapped;
    return true;
}

/* A private whole-text result used exclusively for immediate equality
 * with immutable literal text need not cross a call boundary at all.
 * Compute its observable equivalence class on each original return
 * edge. Only the scalar class returns; the original text is observed
 * and destroyed in its statically established lifetime, including
 * task scopes. This is a closed-call transformation, not an ownership
 * tag, conversion of a view to an owner, or hidden allocation.
 */
enum { TEXT_OBSERVER_CLASSES=8, TEXT_OBSERVER_CALLS=64, TEXT_OBSERVER_ARMS=16 };
typedef struct {
    Instruction *call, *literal, *comparison;
    Instance *caller;
    unsigned value;
} TextObserverCall;

static bool observer_private_op(Instruction *op) {
    return !op->target && !op->reasons && !op->resource && !op->pins &&
           !op->inactive && !op->tail && !op->test_copy && !op->contract;
}
static bool observer_slot_closed(Instance *fn,int slot,Instruction *definition,Instruction *use,
                                 size_t *budget) {
    if (slot<=fn->arguments || slot>=fn->slots) return false;
    for (Instruction *op=fn->first;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op==definition || op==use) continue;
        if (state_reads(op,slot) || state_defines(op,slot)) return false;
    }
    return true;
}
static Instruction *observer_append(Instruction *at, Instruction shape, Instruction *synthetic) {
    Instruction *node=allocate(sizeof(*node));
    shape.token=at->token;
    shape.profile=at->profile;
    shape.test_copy=true;
    shape.test_origin=synthetic;
    *node=shape;
    at->next=node;
    return node;
}
static bool lower_text_observer(Program *p,Instance *fn,size_t *budget) {
    Function *f=fn->function;
    if (fn->result!=STR || fn->results!=1 || fn->result_text_view || fn->restored ||
        fn->recursive || fn->exported || fn->thread_entry || fn->external_variant ||
        fn->entry_dispatch || fn->dispatch_outcomes || fn->tail_outcomes || fn->mock_contract || fn->receiver_result || fn->pointers ||
        fn->projections || fn->proofs || fn->directives || fn->pin_slots || fn->has_handlers ||
        f->addresses || f->receiver || f->contracts || f->captures || f->trial ||
        f->inlining==INLINE_CALL || f->heap_static || f->depth_limit || fn==p->main) return false;
    Instruction *finish=NULL,*join=NULL,*previous=NULL;
    bool typed=false,untyped=false;
    for (Instruction *op=fn->first;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->op==CATCH && op->dst) {
            Type payload=typed_outcome_payload(op);
            typed|=payload && managed_outcome_payload(payload);
            untyped|=!payload;
        }
        if (op->op==FINISH) {
            if (finish || op->imm!=STR || !op->a || !previous || previous->op!=LABEL ||
                !observer_private_op(op)) return false;
            finish=op;join=previous;
        }
        previous=op;
    }
    // Only mixed typed/immutable reason matches need this representation.
    if (!typed || !untyped || !finish || loop_directive(join->target) ||
        join->target->detached || join->target->resume) return false;
    int result=finish->a;
    if (result<=fn->arguments || result>=fn->slots) return false;
    Instruction *arms[TEXT_OBSERVER_ARMS],*store=NULL,*end=NULL;
    unsigned n_arms=0;
    for (Instruction *op=fn->first;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op->op==JUMP && op->target==join->target) {
            if (!store || !end || end->next!=op || n_arms==TEXT_OBSERVER_ARMS ||
                op->imm || op->profile!=store->profile) return false;
            arms[n_arms++]=store;
        } else if (op!=join && op->target==join->target) return false;
        if (op!=finish && state_reads(op,result)) return false;
        bool writes=state_defines(op,result);
        if (writes) {
            if (op->op!=COPY || op->dst!=result || op->imm!=STR || !op->a || op->b || op->c ||
                !observer_private_op(op)) return false;
            store=end=op;continue;
        }
        if (op->op==END_BINDING && end && end->next==op && observer_private_op(op)) {end=op;continue;}
        store=end=NULL;
    }
    if (n_arms<2) return false;
    // Each assignment must have been the unique preparation of a join
    // edge. No hidden other definition can change the equivalence class.
    for (Instruction *op=fn->first;op;op=op->next) if (state_defines(op,result)) {
        bool found=false;
        for (unsigned j=0;j<n_arms;++j) found|=op==arms[j];
        if (!found) return false;
    }
    TextObserverCall calls[TEXT_OBSERVER_CALLS];
    Instruction *literals[TEXT_OBSERVER_CLASSES];
    unsigned n_calls=0,n_classes=0;
    for (Instance *caller=p->instances;caller;caller=caller->next) {
        for (Resource *r=caller->resources;r;r=r->next)
            if (r->cleanup==fn || r->dead_cleanup==fn) return false;
        for (Instruction *op=caller->first;op;op=op->next) {
            if (!*budget) return false;
            --*budget;
            if (op->dispatch) {
                // Address/dispatch paths are not private observation edges.
                for (size_t edge=0;edge<target_count(op);++edge)
                    if (target_at(op,edge)==fn) return false;
                continue;
            }
            if (op->callee!=fn) continue;
            Instruction *literal=op->next,*compare=literal?literal->next:NULL;
            if (caller==fn || caller->restored || caller->proofs || caller->projections ||
                op->op!=INVOKE || op->imm!=STR || !op->dst || op->tail ||
                op->inactive || op->receiver || op->resource || n_calls==TEXT_OBSERVER_CALLS ||
                !literal || literal->op!=TEXT || !observer_private_op(literal) ||
                !compare || compare->op!=COMPARE || !observer_private_op(compare) ||
                (compare->imm!= (STR|(EQ<<8)) && compare->imm!=(STR|(NE<<8))) ||
                !((compare->a==op->dst && compare->b==literal->dst) ||
                  (compare->b==op->dst && compare->a==literal->dst)) ||
                !observer_slot_closed(caller,op->dst,op,compare,budget) ||
                !observer_slot_closed(caller,literal->dst,literal,compare,budget)) return false;
            unsigned k=0;
            while (k<n_classes && (literals[k]->imm!=literal->imm ||
                   memcmp(literals[k]->text,literal->text,(size_t)literal->imm))) ++k;
            if (k==n_classes) {
                if (n_classes==TEXT_OBSERVER_CLASSES) return false;
                literals[n_classes++]=literal;
            }
            calls[n_calls++]=(TextObserverCall){op,literal,compare,caller,k+1};
        }
    }
    if (!n_calls || !n_classes || fn->slots>MAX_SLOTS-(int)(2*n_arms*n_classes)) return false;
    // Preserve the checked result for source-level inference and explicit
    // reports. Only this private physical result and its closed call
    // edges change. Do not cache checked IR selected by its callers.
    fn->observed_text_result=fn->result;
    fn->result=I32;
    fn->text_result_aliases=0;
    finish->imm=I32;
    Instruction *synthetic=allocate(sizeof(*synthetic));
    for (unsigned j=0;j<n_arms;++j) {
        Instruction *arm=arms[j],*after=arm->next;
        int text=arm->a;
        Token *site=arm->token;
        uint8_t profile=arm->profile;
        *arm=(Instruction){.op=CONSTANT,.dst=result,.token=site,.profile=profile};
        Instruction *at=arm;
        Label *done=label();
        for (unsigned k=0;k<n_classes;++k) {
            int literal=fn->slots++,equal=fn->slots++;
            Label *skip=label();
            at=observer_append(at,(Instruction){.op=TEXT,.dst=literal,.imm=literals[k]->imm,.text=literals[k]->text},synthetic);
            at=observer_append(at,(Instruction){.op=COMPARE,.dst=equal,.a=text,.b=literal,.imm=STR|(EQ<<8)},synthetic);
            at=observer_append(at,(Instruction){.op=IF_FALSE,.a=equal,.target=skip},synthetic);
            at=observer_append(at,(Instruction){.op=CONSTANT,.dst=result,.imm=k+1},synthetic);
            at=observer_append(at,(Instruction){.op=JUMP,.target=done},synthetic);
            at=observer_append(at,(Instruction){.op=LABEL,.target=skip},synthetic);
        }
        at=observer_append(at,(Instruction){.op=LABEL,.target=done},synthetic);
        at->next=after;
    }
    for (unsigned j=0;j<n_calls;++j) {
        TextObserverCall c=calls[j];
        c.caller->text_observer_caller=true;
        c.call->imm=I32;
        c.literal->op=CONSTANT;c.literal->imm=c.value;c.literal->text=NULL;
        c.comparison->imm=(c.comparison->imm&~UINT64_C(255))|I32;
    }
    return true;
}
static void lower_closed_text_observers(Program *p) {
    if (p->arch!=ARCH_AMD64 || !p->has_native_managed_outcomes || p->library || p->querying ||
        p->has_models || p->lean_model) return;
    size_t budget=5000000;
    for (Instance *i=p->instances;i && budget;i=i->next) lower_text_observer(p,i,&budget);
}

static void prepare_instance(Program *program, Instance *i) {
    if (!program->has_native_diagnostics) prepare_outcome_layout(program, i);
    uint64_t started = program->timings ? nanos() : 0;
    if (!i->restored) {
        if (program->incremental && !i->compact_raw_known) prepare_compact_body(i);
        split_native_text_joins(program, i);
        for (unsigned lane = 0; lane < 3 && specialize_text_owner_states(program, i); ++lane) {}
        check_flow(i);
        collapse_native_read_aliases(program, i);
        close_linear_list_transfers(program, i);
        close_text_view_aliases(program, i);
        coalesce_piece_rebinds(program, i);
        close_join_argument_loans(program, i);
        defer_native_owner_aliases(program, i);
    }
    if (i->arrays) prepare_first_touch(i);
    if (i->compact_call && !i->restored) verify_compact_call(i);
    if (started) i->checking_ns += nanos() - started;
}

static void finish_instance(Program *program, Instance *i) {
    uint64_t started = program->timings ? nanos() : 0;
    if (!i->storage) assign_storage(i, program);
#ifdef QS_AUDIT_NATIVE
    else {
        Instance expected = *i;
        expected.storage = NULL;
        expected.saved = expected.frame_bytes = expected.full_slots = expected.whole_slots = expected.unique_whole_slots = expected.static_text_slots = expected.borrowed_span_words = expected.packed_slots = expected.view_list_slots = expected.unique_packed_slots = expected.header_list_slots = expected.owned_text_table_slots = expected.call_stack_bytes = 0;
        expected.reads_cpu = 0;
        assign_storage(&expected, program);
        if (expected.saved != i->saved || expected.frame_bytes != i->frame_bytes ||
            expected.full_slots != i->full_slots || expected.whole_slots != i->whole_slots || expected.unique_whole_slots != i->unique_whole_slots ||
            expected.static_text_slots != i->static_text_slots || expected.borrowed_span_words != i->borrowed_span_words || expected.packed_slots != i->packed_slots || expected.view_list_slots != i->view_list_slots || expected.unique_packed_slots != i->unique_packed_slots || expected.header_list_slots != i->header_list_slots || expected.owned_text_table_slots != i->owned_text_table_slots || expected.call_stack_bytes != i->call_stack_bytes || expected.reads_cpu != i->reads_cpu ||
            memcmp(expected.storage, i->storage, (size_t)i->slots * sizeof(Storage)))
            fatal("restored register layout differs from fresh allocation");
    }
#endif
    if (!i->restored) save_checks(program, i);
    prove_ranges(program, i);
    if (started) i->checking_ns += nanos() - started;
}

static void check_instance(Program *program, Instance *i) {
    prepare_instance(program, i);
    finish_instance(program, i);
}

static void retain_entries(Program *program, Instance *checked) {
    bool project = !program->testing && !program->library;
    for (Instance *i = program->instances; i != checked; i = i->next) {
        Function *f = i->function;
        i->retained = i->reachable || (project && !f->module->dependency && !trial_generator(f));
    }
}

static void lower_independent(Program *p, Instance *i) {
    if (restore_checks(p, i)) return;
    Program local = *p;
    lower_body(&local, i, 0);
}

static Function *infer_batch(Program *p, Function *first) {
    unsigned count = 0;
    unsigned available = MAX_INSTANCES - (unsigned)p->instance_count;
    for (Function *f = first; f && count < available && !f->specializations && independent_body(f); f = f->next)
        ++count;
    if (!count) return NULL;
    Instance **items = count < 32 ? NULL : allocate(count * sizeof(*items));
    Function *f = first;
    for (unsigned n = 0; n < count; ++n) {
        Type args[MAX_ARGS];
        for (int j = 0; j < f->count; ++j) args[j] = f->params[j].type;
        Instance *i = new_instance(p, f, args);
        i->result = declared_result(i);
        if (items) items[n] = i;
        else lower_independent(p, i);
        if (n + 1 < count) f = f->next;
    }
    if (items) parallel_inference(p, items, count, lower_independent);
    return f;
}

void analyze(Program *program) {
    group_inputs(program);
    prepare_continuations(program);
    prepare_records(program);
    propagate_yields(program);
    prepare_atomics(program);
    prepare_lemmas(program);
    resolve_destroyers(program);
    prepare_contexts(program);
    if (program->has_models) prepare_models(program);
    check_implementations(program);
    bool batches = program->jobs > 1 && !program->contexts && !program->cpu_regions &&
                   !program->library && !program->querying && !program->testing && !program->has_tasks;
    for (Module *m = program->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next)
            if (!generic_record(r)) value_slots(r->type);
        for (Function *f = m->functions; f; f = f->next) {
            if (f->test || (f->yields && !f->implicit) || f->inlined) continue;
            if (batches && m->name_count >= 32) {
                Function *last = infer_batch(program, f);
                if (last) {
                    f = last;
                    continue;
                }
            }
            bool entry = !f->receiver && m == program->root && is(f->name, "main") && notebook_entry(program, f);
            if (entry && f->count) unsupported(f->name, "main parameters");
            if (entry && program->library) error(f->name, "library cannot declare main");
            Type types[MAX_ARGS];
            bool concrete = (!f->scheme || !f->scheme->dimensions) && !generic_record(f->receiver);
            for (int i = 0; i < f->count; ++i) {
                types[i] = f->params[i].type;
                if (!types[i]) concrete = false;
            }
            bool exported = !f->receiver && !trial_generator(f) && program->library && m == program->root &&
                            !private_name(f->name);
            if (exported) {
                for (int j = 0; j < f->count; ++j)
                    if (f->params[j].atomic) error(f->name, "an atomic pointer cannot cross the C ABI");
            }
            if (entry || exported) {
                for (Node *n = f->contracts; n; n = n->next) {
                    if (n->mode && is(n->token, "requires"))
                        error(n->token, "an external entry cannot assume a proof-only precondition");
                }
            }
            if (exported && (!concrete || !f->result)) error(f->name, "exports require an explicit signature");
            if (!concrete) continue;
            if ((program->contexts || program->cpu_regions) && !entry && !exported) continue;
            Instance *i = cpu_entry(program, f, types, entry || exported);
            if (entry) {
                if (!f->implicit && i->result != I32 && i->result != VOID && i->result != NEVER)
                    error(f->name, "main must return int or void");
                program->main = i;
            }
            i->exported = exported;
            i->used = entry || exported;
            i->reachable = exported || (entry && (!program->testing || program->notebook_tests));
        }
    }
    retain_entries(program, NULL);
    for (Module *m = program->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            if (!f->test) continue;
            unsigned level = f->all_variants ? program->explicit_target ? program->cpu : PROFILE_V4 : 0;
            do {
                unsigned profile = f->all_variants ? PROFILE_GUARDED | level : 0;
                Instance *i = specialize_profile(program, f, NULL, 0, NULL, profile);
                check_mocks(program, i);
                i->used = true;
                bool selected = (!f->example || program->examples || m->source.book) && trial_selected(program, i);
                i->retained = i->reachable = program->testing && selected && !m->dependency && notebook_entry(program, f);
            } while (level && --level);
        }
    }
    if (program->contexts || program->cpu_regions) {
        Instance *checked = program->instances;
        mark_performs(program);
        for (Module *m = program->modules; m; m = m->next) {
            for (Function *f = m->functions; f; f = f->next) {
                if (f->test || (f->yields && !f->implicit) || f->inlined || f->specializations || generic_record(f->receiver) ||
                    (f->scheme && f->scheme->dimensions) || f->started || f->pauses || f->performs) continue;
                Type types[MAX_ARGS];
                int j = 0;
                while (j < f->count && f->params[j].type) {
                    types[j] = f->params[j].type;
                    ++j;
                }
                if (j == f->count) cpu_entry(program, f, types, false);
            }
        }
        retain_entries(program, checked);
    }
    for (Module *m = program->modules; m; m = m->next) {
        for (Function *f = m->lambdas; f; f = f->next) {
            Type types[MAX_ARGS];
            int j = 0;
            while (j < f->count && f->params[j].type) {
                types[j] = f->params[j].type;
                ++j;
            }
            if ((f->owner && !f->owner->specializations) || f->started) continue;
            if (!f->specializations && j == f->count) cpu_entry(program, f, types, false);
        }
    }
    if (program->dispatch) lower_body(program, program->dispatch, 0);
    refuse_unreached_starts(program);
    stabilize_results(program);
    specialize_physical_outcomes(program);
    if (program->has_invariants) validate_invariants(program);
    if (program->contexts) resolve_view_calls(program);
    if (program->conformance) prepare_conformance(program);
    link_cleanup(program);
    for (Instance *i = program->instances; i && !program->has_native_cleanup_outcomes; i = i->next)
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup && typed_outcome_return(r->cleanup)) {
                program->has_native_cleanup_outcomes = true;
                break;
            }
    if (program->has_tasks) resolve_tasks(program);
    prepare_typed_tail_rows(program);
    prepare_dispatch_outcome_rows(program);
    if (program->has_native_task_outcomes && program->has_failure_destroyers)
        program->has_native_cleanup_outcomes = true;
    for (Instance *i = program->instances; program->arch == ARCH_AMD64 && i && !program->has_native_managed_outcomes; i = i->next) {
        OutcomeRow rows[] = {i->outcome_active, i->outcome_result, i->function->outcome_row};
        for (unsigned k = 0; k < sizeof(rows) / sizeof(*rows) && !program->has_native_managed_outcomes; ++k)
            for (size_t j = 0; j < rows[k].count; ++j)
                if (managed_outcome_payload(rows[k].items[j].payload)) {
                    program->has_native_managed_outcomes = true;
                    break;
                }
    }
    program->has_native_diagnostics = program->has_native_task_outcomes || program->has_native_managed_outcomes ||
                                      program->has_native_cleanup_outcomes;
    if (!program->has_native_diagnostics && program->arch == ARCH_AMD64)
        for (Instance *i = program->instances; i && !program->has_native_diagnostics; i = i->next)
            if (i->outcome_active.count)
                for (Resource *r = i->resources; r; r = r->next)
                    if (r->cleanup) {
                        program->has_native_diagnostics = true;
                        break;
                    }
    resolve_stack_arguments(program);
    infer_table_result_loans(program);
    prepare_reason_spans(program);
    lower_closed_text_observers(program);
    if (compact_calls_allowed(program)) select_compact_calls(program);
    bool piece_results = native_piece_result_candidates(program);
    bool post_flow_arguments = piece_results || typed_argument_flow_candidates(program) ||
                               native_scalar_slice_result_candidates(program) || program->has_native_diagnostics;
    if (!post_flow_arguments) select_typed_arguments(program);
    bool cells = projected_cell_candidates(program);
    bool tables = native_table_call_candidates(program);
    bool text_results = native_unique_text_result_candidates(program);
    bool list_results = native_unique_list_result_candidates(program);
    bool owned_tasks = native_owned_worker_candidates(program);
    bool thread_spans = native_thread_span_candidates(program);
    bool thread_lists = native_thread_list_result_candidates(program);
    bool parallel_outputs = native_parallel_output_candidates(program);
    if (parallel_outputs || cells || tables || text_results || list_results || piece_results || post_flow_arguments || owned_tasks || thread_spans || thread_lists ||
        frame_register_candidates(program)) {
        parallel(program, prepare_instance);
        check_mutating_value_calls(program);
        if (program->has_native_diagnostics) {
            if (program->has_tasks && (program->has_native_task_outcomes || program->has_native_cleanup_outcomes))
                connect_tasks(program);
            if (program->has_native_cleanup_outcomes) {
                unsigned *ordinals = allocate((program->instance_count + 1u) * sizeof(*ordinals));
                unsigned *reasons = diagnostic_cleanup_reasons(program, ordinals);
                propagate_native_outcomes(program, reasons);
                for (Instance *i = program->instances; i; i = i->next) {
                    i->ordinal = ordinals[i->ordinal];
                    for (Resource *r = i->resources; r; r = r->next)
                        if (r->cleanup && typed_outcome_return(r->cleanup)) r->cleanup->native_cleanup_entry = true;
                    for (Instruction *op = i->first; op; op = op->next)
                        if (op->op == TASK_SPAWN && typed_outcome_return(op->callee))
                            program->has_native_task_outcomes = true;
                }
            } else if (program->has_native_task_outcomes) propagate_native_outcomes(program, NULL);
            // Worker/cleanup rows can grow after the initial type pass.
            // Recompute the private ABI union before sizing diagnostics.
            prepare_typed_tail_rows(program);
            prepare_dispatch_outcome_rows(program);
            select_native_outcome_text_modes(program);
            select_native_outcome_list_homes(program);
            select_native_thread_groups(program);
            select_native_diagnostics(program);
            program->has_native_diagnostics = program->has_native_task_outcomes;
            for (Instance *i = program->instances; i && !program->has_native_diagnostics; i = i->next)
                program->has_native_diagnostics = i->diagnostic_stride != 0;
            parallel(program, prepare_outcome_layout);
        }
        if (post_flow_arguments) {
            prepare_reason_spans(program);
            // Borrowed results need exact scheduled owner deaths and
            // aggregate packets need the expanded per-leaf copies. Select
            // closed ABI components after flow, before frame layout, once.
            if (piece_results) prepare_native_piece_results(program);
            prepare_native_product_results(program);
            prepare_native_scalar_slice_results(program);
            select_typed_arguments(program);
            if (piece_results) select_native_piece_results(program);
            select_native_product_results(program);
            cells = projected_cell_candidates(program);
            tables = native_table_call_candidates(program);
            text_results = native_unique_text_result_candidates(program);
            list_results = native_unique_list_result_candidates(program);
        }
        if (cells) select_native_cells(program);
        if (tables) select_native_table_calls(program);
        if (text_results) select_native_unique_text_results(program);
        if (list_results) select_native_unique_list_results(program);
        // A returned scalar range may use the native packet only when the
        // closed unique-owner proof succeeds at every call edge. Reject
        // the provisional producer and recompute connected ABIs if not.
        while (reject_unproved_scalar_slice_results(program)) {
            select_typed_arguments(program);
            select_native_product_results(program);
            if (projected_cell_candidates(program)) select_native_cells(program);
            if (native_table_call_candidates(program)) select_native_table_calls(program);
            if (native_unique_text_result_candidates(program)) select_native_unique_text_results(program);
            if (native_unique_list_result_candidates(program)) select_native_unique_list_results(program);
        }
        select_native_list_take_calls(program);
        select_native_outcome_list_entries(program);
        select_native_rest_borrow_results(program);
        if (thread_lists) select_native_thread_list_results(program);
        if (thread_spans) select_native_thread_spans(program);
        if (parallel_outputs) select_native_parallel_outputs(program);
        if (owned_tasks) select_native_owned_worker_packets(program);
        if (program->has_native_task_outcomes) {
            for (Instance *i = program->instances; i; i = i->next)
                for (Instruction *op = i->first; op; op = op->next) {
                    if (!i->retained || op->inactive) continue;
                    if (op->op == TASK_SPAWN && !op->callee->task_word_packet)
                        unsupported(op->token, "typed task outcomes require native word workers");
                    if (op->op == THREAD_START && thread_native_diagnostics(op->callee) &&
                        (!op->callee->thread_word_packet || native_thread_span_packet(op->callee)))
                        unsupported(op->token, "native typed threads require plain word packets");
                    if (op->op == THREAD_START && sim_threads(i) && !op->callee->thread_word_packet)
                        unsupported(op->token, "native typed simulation requires native word thread packets");

                }
            program->task_word_packets = TASK_RUNTIME_NATIVE_OUTCOMES;
        }
        prepare_reason_spans(program);
        select_frame_register_results(program);
        parallel(program, finish_instance);
    } else {
        parallel(program, check_instance);
        check_mutating_value_calls(program);
    }
    if (program->has_tasks && !program->has_native_task_outcomes && !program->has_native_cleanup_outcomes) connect_tasks(program);
    index_callers(program);
    propagate_ranges(program);
    for (Instance *i = program->instances; i; i = i->next)
        if (i->stack_args || i->arrays || i->format_bounds) argument_storage(i);
    check_obligations(program);
    if (program->testing) cover_inventory(program);
    expand_directives(program);
    select_native_snapshot_moves(program);
    bound_compact_calls(program);
    stack_analysis(program);
    select_accounted_frames(program);
    select_static_stack_guards(program);
    select_typed_register_results(program);
    solve_graph(program);
    layout_atomics(program);
    check_parallel_effects(program);
    if (program->cpu_regions) prepare_variants(program);
    check_outcomes(program);
    check_heap_bounds(program);
    validate_interfaces(program);
    for (Instance *i = program->instances; i; i = i->next)
        if (i->has_precheck) check_prechecks(program, i);
    check_effects(program);
    check_waitfree(program);
    validate_requirements(program);
    trial_validate(program);
    if (program->catalogs) validate_database(program);
    for (Instance *i = program->instances; i; i = i->next) check_duties(i);
    report_usage(program);
    if (program->warnings && program->warnings_as_errors) fatal("warnings treated as errors");
    instance_keys(program);
    if (program->coverage) cover_cases(program);
}

void print_inference(Program *p, bool inference_all) {
    unsigned count = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained || i->function->implicit || i->function->test ||
            (!inference_all && i->function->name->source != &p->root->source)) continue;
        ++count;
        printf("%s: %s result %s\n", i->function->name->text,
               i->seed_result ? (i->recursive ? "recursive seed" : "algebraic") : "checked", type_string(i->observed_text_result ? i->observed_text_result : i->result));
        if (inference_all) {
            Token *name = i->function->name;
            printf("  inference instance: %s:%u:%u\t%s(", name->source->path, name->line, name->column, name->text);
            for (int j = 0; j < i->function->count; ++j) {
                printf("%s%s", j ? ", " : "", type_string(i->args[j]));
                uint32_t shape = parameter_shape(i, j);
                if (shape) printf("[%u]", shape);
            }
            printf(")\t%s\n", context_key(i));
        }
        if (!i->seed_result && i->principal_gap)
            printf("  inference gap: %s\n", i->principal_gap);
    }
    if (inference_all) printf("inference report complete: %u instances\n", count);
}

void inspect(Program *p) {
    printf("target %s, vector width %u bytes\n", target_label(p), target_width(p));
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable) continue;
        Function *f = i->function;
        printf("%s%s%s%s %s(", access_type(i->result, f->result_access), i->outcomes & NONE ? "?" : "",
               i->outcomes & ERROR ? " err" : "", i->outcomes & PANIC ? " panic" : "", f->name->text);
        for (int j = 0; j < f->count; ++j) {
            unsigned access = i->text_access ? i->text_access[j] : TEXT_READ;
            uint32_t shape = parameter_shape(i, j);
            const char *name = f->params[j].name->text;
            if (!shape) printf("%s%s %s", j ? ", " : "", access_type(i->args[j], access), name);
            else if (string(i->args[j]))
                printf("%s%s[%u] %s", j ? ", " : "", access_type(i->args[j], access), shape, name);
            else printf("%s%s %s[%u]", j ? ", " : "", type_string(element(i->args[j])), name, shape);
        }
        const char *context = context_key(i);
        if (*context) printf(") [%s]\n", context);
        else puts(")");
        native_report(p, i);
        for (Instruction *op = i->first; op; op = op->next) {
            Dispatch *d = op->dispatch;
            if (!d || op->inactive) continue;
            if (!d->base) {
                printf("  target %s via startup table\n", d->contract->name->text);
                continue;
            }
            if (d->base->interface && d->base->interface->kind == CALLABLE) {
                printf("  %s ->", d->base->name->text);
                for (size_t j = 0; j < d->count; ++j)
                    printf("%s %s", j ? "," : "", d->targets[j]->function->name->text);
                putchar('\n');
                continue;
            }
            printf("  dyn %s.%s ->", d->base->name->text, d->contract->name->text);
            for (size_t j = 0; j < d->count; ++j)
                printf(" %s.%s", d->receivers[j]->name->text, d->targets[j]->function->name->text);
            putchar('\n');
        }
    }
}

static void output_bound(Program *p, Instance *i) {
    Function *f = i->function;
    Node *body = function_body(p, f)->a;
    if (body && body->kind == RETURN && !body->next && body->a) {
        Node *v = body->a;
        if (v->kind == ARRAY) {
            int size = 0;
            for (Node *item = v->a; item; item = item->next) ++size;
            printf("  output: %d elements\n", size);
            return;
        }
        if (v->kind == COMPREHENSION && v->b->kind == IDENT) {
            for (int j = 0; j < f->count; ++j) {
                char *param = f->params[j].name->text;
                if (is(v->b->token, param) && sequence(i->args[j])) {
                    printf("  output: at most %s.len() elements, no constant maximum inferred\n", param);
                    return;
                }
            }
        }
    }
    unsigned length;
    if (output_length_bound(p, i, &length)) printf("  output: at most %u elements\n", length);
    else puts("  output: unknown");
}

void bounds(Program *program) {
    for (Instance *i = program->instances; i; i = i->next) {
        Function *f = i->function;
        if (f->test && !program->testing) continue;
        printf("%s\n", f->name->text);
        if (i->uses) context_bounds(i);
        if (i->result & LIST) output_bound(program, i);
        report_heap_bound(program, i);
        if (f->heap) printf("  %s heap ceiling: %u bytes\n", f->heap_static ? "static" : "runtime", f->heap_limit);
        printf("  frame: %u bytes including call reserve\n", frame_size(i));
    }
}
