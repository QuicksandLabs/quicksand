#include "sim.h"
#include "pages.h"
#include "task_layout.h"
#ifdef QS_SIM_NATIVE_OUTCOMES
#include "native_task_outcome.h"
#define SIM_TARGET_PARAM , const NativeDiagnosticTarget *target
#define SIM_DEFAULT_TARGET , NULL
#define SIM_OUTCOME_PARAM , const NativeDiagnosticPlan *outcome
#define SIM_DEFAULT_OUTCOME , NULL
#else
#define SIM_TARGET_PARAM
#define SIM_DEFAULT_TARGET
#define SIM_OUTCOME_PARAM
#define SIM_DEFAULT_OUTCOME
#endif
#ifdef QS_ASAN
#include <sanitizer/common_interface_defs.h>
#endif

enum {
    SIM_READY, SIM_SLEEPING, SIM_WAITING, SIM_DONE,
    SIM_OVERHEAD = STACK_RECOVERY + 2 * STACK_GRANULE, SIM_LOCAL = 8
};

typedef struct SimTask SimTask;
typedef struct SimScope SimScope;

struct SimScope {
    SimTask *first, *last;
    SimScope *outer;
#ifdef QS_SIM_NATIVE_OUTCOMES
    unsigned char *diagnostics;
    size_t diagnostic_stride;
#endif
};

typedef ThreadEntry SimEntry;

typedef struct {
    size_t stack, limit, stack_limit;
    WorkBudget *budget;
    Frame *frame;
    Region *region;
    PageCache *placement;
    Value *authority;
    const Request *request;
    Diagnostic error, secondary;
} Activation;

struct SimTask {
    uint64_t group_link, wake;
    unsigned id;
    uint16_t phase;
    bool words, typed;
    unsigned arguments, results, index, mapped;
    void *mapping, *sp;
    SimEntry entry;
#ifdef QS_SIM_NATIVE_OUTCOMES
    const NativeDiagnosticPlan *outcome;
#endif
    SimTask *parent, *waiting;
    SimTask *before, *after;
    SimScope *owner, *scope, body;
    WorkBudget *lent;
    Activation context;
#ifdef QS_ASAN
    void *fake_stack;
    const void *bottom;
    size_t size;
#endif
};

_Static_assert(offsetof(SimTask, group_link) == 0 && offsetof(SimTask, wake) == 8, "separate group link and timer deadline");

struct Simulation {
    SimTask root;
    SimTask *current, *retired;
    SimTask *local[2 * SIM_LOCAL], **ready, **timers;
    Allocation *queues;
    State *state;
    Trial *trial;
    uint64_t *clock;
    uint64_t signature;
    void (*outer_budget_tasks)(State *, WorkBudget *);
    unsigned created, site, lanes, running, sleeping, active, capacity;
#ifdef QS_ASAN
    SimTask *from;
#endif
};

static void sim_save(State *s, Activation *context) {
    *context = (Activation){
        .stack = s->stack, .limit = s->limit, .stack_limit = s->stack_limit, .budget = s->budget,
        .frame = s->frame, .region = s->region, .placement = s->placement, .authority = s->authority,
        .request = s->request, .error = {s->tag, s->line, s->problem, false, s->reason}, .secondary = s->secondary
    };
}

static void sim_load(State *s, Activation *context) {
    s->stack = context->stack;
    s->limit = context->limit;
    s->stack_limit = context->stack_limit;
    s->budget = context->budget;
    s->frame = context->frame;
    s->region = context->region;
    s->placement = context->placement;
    s->authority = context->authority;
    s->request = context->request;
    s->tag = context->error.tag;
    s->line = context->error.line;
    s->problem = context->error.problem;
    s->reason = context->error.reason;
    s->secondary = context->secondary;
}

static int sim_await_object(State *s, void *out, SimTask *task SIM_TARGET_PARAM);

static void sim_drain(State *s, SimScope *scope) {
    while (scope->first) {
        SimTask *child = scope->first;
#ifdef QS_SIM_NATIVE_OUTCOMES
        NativeDiagnosticTarget destination = native_diagnostic_target(scope->diagnostics, scope->diagnostic_stride,
                                                                       s->reason, s->secondary.reason);
#define SIM_DRAIN_TARGET , &destination
#else
#define SIM_DRAIN_TARGET
#endif
        if (s->tag) {
            CleanupState saved;
            begin_cleanup(s, &saved);
            int status = sim_await_object(s, NULL, child SIM_DRAIN_TARGET);
            end_cleanup(s, &saved, status);
        } else sim_await_object(s, NULL, child SIM_DRAIN_TARGET);
    }
#undef SIM_DRAIN_TARGET
}

static bool sim_reserve(Simulation *pool) {
    if (pool->active < pool->capacity) return true;
    if (pool->capacity >= THREAD_CORES) return false;
    unsigned capacity = pool->capacity * 2;
    Allocation *queues = acquire_unique(pool->state, 2 * capacity * sizeof(SimTask *));
    if (!queues) return false;
    SimTask **ready = (SimTask **)(void *)queues->data;
    move_bytes(ready, pool->ready, pool->running * sizeof(SimTask *));
    move_bytes(ready + capacity, pool->timers, pool->sleeping * sizeof(SimTask *));
    if (pool->queues) reclaim_local(pool->queues);
    pool->queues = queues;
    pool->ready = ready;
    pool->timers = ready + capacity;
    pool->capacity = capacity;
    return true;
}

static uint64_t sim_position(SimTask *task) {
    return trial_mix(((uint64_t)task->id << 32) | task->index);
}

static void sim_ready(Simulation *pool, SimTask *task) {
    task->phase = SIM_READY;
    task->index = pool->running++;
    pool->ready[task->index] = task;
    pool->signature ^= sim_position(task);
}

static void sim_pause(Simulation *pool, SimTask *task, unsigned phase) {
    pool->signature ^= sim_position(task);
    task->phase = phase;
    SimTask *last = pool->ready[--pool->running];
    if (last == task) return;
    pool->signature ^= sim_position(last);
    last->index = task->index;
    pool->ready[last->index] = last;
    pool->signature ^= sim_position(last);
}

static bool sim_earlier(SimTask *a, SimTask *b) {
    return a->wake < b->wake || (a->wake == b->wake && a->id < b->id);
}

static void sim_timer(Simulation *pool, SimTask *task) {
    unsigned j = pool->sleeping++;
    while (j && sim_earlier(task, pool->timers[(j - 1) / 2])) {
        pool->timers[j] = pool->timers[(j - 1) / 2];
        j = (j - 1) / 2;
    }
    pool->timers[j] = task;
}

static void sim_wake(Simulation *pool) {
    if (!pool->sleeping) __builtin_trap();
    *pool->clock = pool->timers[0]->wake;
    do {
        sim_ready(pool, pool->timers[0]);
        SimTask *last = pool->timers[--pool->sleeping];
        unsigned j = 0;
        while (j * 2 + 1 < pool->sleeping) {
            unsigned child = j * 2 + 1;
            if (child + 1 < pool->sleeping && sim_earlier(pool->timers[child + 1], pool->timers[child])) ++child;
            if (!sim_earlier(pool->timers[child], last)) break;
            pool->timers[j] = pool->timers[child];
            j = child;
        }
        pool->timers[j] = last;
    } while (pool->sleeping && pool->timers[0]->wake == *pool->clock);
}

static void sim_reclaim(Simulation *pool) {
#ifdef QS_ASAN
    __sanitizer_finish_switch_fiber(pool->current->fake_stack, &pool->from->bottom, &pool->from->size);
#endif
    SimTask *task = pool->retired;
    if (!task) return;
    if (linux_call(11, (long)task->mapping, task->mapped, 0, 0, 0, 0)) __builtin_trap();
    pool->state->heap -= task->mapped;
    task->mapping = task->sp = NULL;
    task->mapped = 0;
    --pool->active;
    pool->retired = NULL;
}

void rt_sim_point(State *s, unsigned site) {
    Simulation *pool = s->simulation;
    if (!pool->running) sim_wake(pool);
    uint64_t signature = trial_mix(((uint64_t)pool->current->id << 32) | site) ^ pool->lanes ^ pool->signature;
    unsigned index = pool->running > 1 ? trial_schedule(pool->trial, pool->site, signature, pool->running) : 0;
    SimTask *next = pool->ready[index];
    if (pool->active > 1) trial_observe(pool->trial, OBS_SCHEDULE, site, next->id);
    SimTask *previous = pool->current;
    if (next == previous) return;
    sim_save(s, &previous->context);
    sim_load(s, &next->context);
    pool->current = next;
#ifdef QS_ASAN
    pool->from = previous;
    __sanitizer_start_switch_fiber(previous->phase == SIM_DONE ? NULL : &previous->fake_stack, next->bottom, next->size);
#endif
    sim_switch(&previous->sp, next->sp, pool);
    sim_reclaim(pool);
}

void rt_sim_sleep(State *s, unsigned site, uint64_t until) {
    Simulation *pool = s->simulation;
    if (until > *pool->clock) {
        sim_pause(pool, pool->current, SIM_SLEEPING);
        pool->current->wake = until;
        sim_timer(pool, pool->current);
    }
    rt_sim_point(s, site);
}

#ifndef QS_SIM_NATIVE_OUTCOMES
static Value *sim_values(SimTask *task) {
    return (Value *)(void *)(task + 1);
}
#endif

static uint64_t *sim_words(SimTask *task) {
    return (uint64_t *)(void *)((unsigned char *)(task + 1) +
                                (task->typed ? sizeof(TaskResultTransfer) : 0));
}

static TaskResultTransfer sim_result_transfer(SimTask *task) {
    TaskResultTransfer transfer;
    __builtin_memcpy(&transfer, task + 1, sizeof(transfer));
    return transfer;
}

#ifdef QS_SIM_NATIVE_OUTCOMES
static unsigned char *sim_native_payload(SimTask *task) {
    return (unsigned char *)(void *)(sim_words(task) + task->arguments + task->results);
}
#endif

static _Noreturn void sim_run(Simulation *pool) {
    sim_reclaim(pool);
    State *s = pool->state;
    SimTask *task = pool->current;
#ifdef QS_SIM_NATIVE_OUTCOMES
    if (task->outcome)
        call_native_task_outcome(s, task->outcome, (uintptr_t)task->entry.word, sim_words(task),
                                 sim_words(task) + task->arguments, sim_native_payload(task));
    else
#endif
#ifndef QS_SIM_NATIVE_OUTCOMES
    if (task->words)
#endif
    {
        uint64_t *arguments = sim_words(task);
        task->entry.word(s, arguments + task->arguments, arguments);
    }
#ifndef QS_SIM_NATIVE_OUTCOMES
    else {
        Value *arguments = sim_values(task);
        task->entry.value(s, arguments + task->arguments, arguments);
    }
#endif
    sim_drain(s, &task->body);
    sim_pause(pool, task, SIM_DONE);
    if (task->parent->waiting == task) sim_ready(pool, task->parent);
    pool->retired = task;
    rt_sim_point(s, UINT32_MAX);
    __builtin_trap();
}

static bool sim_stack(State *s, SimTask *task, unsigned limit) {
    if (!limit || limit > MAX_STACK) return false;
    unsigned stack = (limit + STACK_GRANULE - 1) & ~(STACK_GRANULE - 1u);
    unsigned bytes = stack + SIM_OVERHEAD;
    if (available_heap(s) < bytes) return false;
    long mapping = linux_call(9, 0, bytes, 0, 34, -1, 0);
    if (mapping < 0) return false;
    if (!mapping || linux_call(10, mapping + STACK_GRANULE, bytes - 2 * STACK_GRANULE, 3, 0, 0, 0)) {
        linux_call(11, mapping, bytes, 0, 0, 0, 0);
        return false;
    }
    task->mapping = (void *)(uintptr_t)mapping;
    task->mapped = bytes;
#ifdef QS_ASAN
    task->bottom = (unsigned char *)task->mapping + STACK_GRANULE;
    task->size = bytes - 2 * STACK_GRANULE;
#endif
    task->context.stack_limit = (limit + 15) & ~15u;
    uintptr_t *top = (uintptr_t *)(void *)((unsigned char *)task->mapping + bytes - STACK_GRANULE);
    task->sp = top - 8;
    void (*entry)(Simulation *) = sim_run;
    _Static_assert(sizeof(entry) == sizeof(uintptr_t), "native return address size");
    __builtin_memcpy(top - 2, &entry, sizeof(entry));
    s->heap += bytes;
    return true;
}

static void sim_finish_budget(State *s, WorkBudget *budget) {
    Simulation *pool = s->simulation;
    if (!pool) return;
    SimTask *parent = pool->current;
    for (SimScope *scope = parent->scope; scope; scope = scope->outer)
        for (SimTask *task = scope->first; task; task = task->after) {
            if (task->lent != budget) continue;
            if (task->phase != SIM_DONE) {
                sim_pause(pool, parent, SIM_WAITING);
                parent->waiting = task;
                rt_sim_point(s, UINT32_MAX - 2);
                parent->waiting = NULL;
            }
            task->lent = NULL;
        }
}

static int finish_sim_scope(State *s, SimScope *scope) {
    Simulation *pool = s->simulation;
    if (!pool || pool->current->scope != scope) __builtin_trap();
    sim_drain(s, scope);
    if (scope->outer) {
        pool->current->scope = scope->outer;
        reclaim_local(allocation_of_payload(scope));
        return (int)s->tag;
    }
    if (scope != &pool->root.body) __builtin_trap();
    s->finish_budget_tasks = pool->outer_budget_tasks;
    s->simulation = NULL;
    if (pool->queues) reclaim_local(pool->queues);
    reclaim_local(allocation_of_payload(pool));
    return (int)s->tag;
}

static int sim_close(State *s, void *out, void *opaque) {
    (void)out;
    return finish_sim_scope(s, (SimScope *)opaque);
}

int rt_sim_open(State *s, Duty *node, uint64_t count, uint64_t schema, unsigned slot
#ifdef QS_SIM_NATIVE_OUTCOMES
                , const NativeDiagnosticScope *diagnostics
#endif
                ) {
    if (s->simulation || !count || count > THREAD_CORES || s->region || s->authority || s->request)
        return failure(s, E_DENIED);
    Allocation *storage = acquire_unique(s, sizeof(Simulation));
    if (!storage) return failure(s, E_MEMORY);
    Simulation *pool = (Simulation *)(void *)storage->data;
    Trial *trial = (Trial *)s->targets[slot];
    *pool = (Simulation){.state = s, .trial = trial, .clock = trial_clock(trial), .site = (unsigned)schema,
                         .lanes = (unsigned)count, .current = &pool->root, .active = 1,
                         .ready = pool->local, .timers = pool->local + SIM_LOCAL, .capacity = SIM_LOCAL,
                         .outer_budget_tasks = s->finish_budget_tasks};
#ifdef QS_SIM_NATIVE_OUTCOMES
    if (diagnostics) {
        pool->root.body.diagnostics = diagnostics->data;
        pool->root.body.diagnostic_stride = diagnostics->stride;
    }
#endif
    pool->root.scope = &pool->root.body;
    sim_ready(pool, &pool->root);
    s->simulation = pool;
    s->finish_budget_tasks = sim_finish_budget;
    rt_track(s, node, pool->root.scope, sim_close);
    return OK;
}

int rt_sim_enter(State *s, Duty *node, uint64_t count
#ifdef QS_SIM_NATIVE_OUTCOMES
                , const NativeDiagnosticScope *diagnostics
#endif
                ) {
    Simulation *pool = s->simulation;
    if (!pool || !count || count > THREAD_CORES || s->region || s->authority || s->request)
        return failure(s, E_DENIED);
    Allocation *storage = acquire_unique(s, sizeof(SimScope));
    if (!storage) return failure(s, E_MEMORY);
    SimScope *scope = (SimScope *)(void *)storage->data;
    *scope = (SimScope){.outer = pool->current->scope};
#ifdef QS_SIM_NATIVE_OUTCOMES
    if (diagnostics) {
        scope->diagnostics = diagnostics->data;
        scope->diagnostic_stride = diagnostics->stride;
    }
#endif
    pool->current->scope = scope;
    rt_track(s, node, scope, sim_close);
    return OK;
}

int rt_sim_close(State *s, Duty *node) {
    SimScope *scope = node->payload;
    rt_consume(s, node);
    return finish_sim_scope(s, scope);
}

static inline __attribute__((always_inline)) int sim_spawn(State *s, uint64_t *handle, const void *args, SimEntry entry,
                                                              unsigned layout, unsigned stack, bool words,
                                                              bool typed, bool thread SIM_OUTCOME_PARAM) {
    Simulation *pool = s->simulation;
    unsigned count = task_argument_count(layout), results = words ? task_result_count(layout, true) : (layout & ~TASK_STATE) >> 16;
    TaskResultTransfer transfer = NULL;
#ifdef QS_SIM_NATIVE_OUTCOMES
    if (!words || (outcome && !native_task_plan_valid(outcome, results))) return failure(s, E_DENIED);
    size_t native_bytes = task_native_bytes(outcome);
#endif
    if (typed) {
        if (!words || (results != 1
#ifdef QS_SIM_NATIVE_OUTCOMES
            && !(outcome && (outcome->success_type & LIST) && results == 2)
#endif
            ) || !entry.typed || !entry.typed->entry || !entry.typed->transfer)
            return failure(s, E_DENIED);
        transfer = entry.typed->transfer;
        entry.word = entry.typed->entry;
    }
    if (!pool || s->region || s->authority || s->request || !(words ? entry.word != NULL : entry.value != NULL) ||
        pool->created == UINT32_MAX || count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value) ||
        (words && results > TASK_MAX_WORD_CELLS))
        return failure(s, E_DENIED);
    if (!sim_reserve(pool)) return failure(s, E_MEMORY);
    Allocation *storage = acquire_unique(s, sizeof(SimTask) + task_payload_bytes(count, results, words) +
                                            (typed ? sizeof(transfer) : 0)
#ifdef QS_SIM_NATIVE_OUTCOMES
                                            + native_bytes
#endif
                                            );
    if (!storage) return failure(s, E_MEMORY);
    SimTask *task = (SimTask *)(void *)storage->data;
    SimTask *parent = pool->current;
    SimScope *owner = thread ? &parent->body : parent->scope;
    *task = (SimTask){.parent = parent, .entry = entry, .arguments = count, .results = results, .words = words, .typed = typed,
                      .before = owner->last, .owner = owner, .scope = &task->body, .lent = s->budget};
#ifdef QS_SIM_NATIVE_OUTCOMES
    task->outcome = outcome;
    if (outcome) {
        unsigned char *packet = sim_native_payload(task);
        if (native_bytes) __builtin_memset(packet, 0, native_bytes);
        task->body.diagnostics = packet + task_primary_bytes(outcome) + diagnostic_stride(outcome->secondary_bytes);
        task->body.diagnostic_stride = diagnostic_stride(outcome->scope_bytes);
    }
#endif
    task->context = (Activation){.limit = s->limit, .budget = s->budget, .placement = s->placement,
                                 .error.line = s->line};
    if (!sim_stack(s, task, stack)) {
        reclaim_local(storage);
        return failure(s, E_MEMORY);
    }
    task->id = ++pool->created;
    trial_launched(pool->trial, pool->created);
#ifndef QS_SIM_NATIVE_OUTCOMES
    if (words)
#endif
    {
        if (typed) __builtin_memcpy(task + 1, &transfer, sizeof(transfer));
        uint64_t *values = sim_words(task);
        const uint64_t *input = args;
        for (unsigned j = 0; j < count; ++j) values[j] = input[j];
        for (unsigned j = 0; j < results; ++j) values[count + j] = 0;
    }
#ifndef QS_SIM_NATIVE_OUTCOMES
    else {
        Value *values = sim_values(task);
        const Value *input = args;
        for (unsigned j = 0; j < count; ++j) values[j] = retain(input[j]);
        for (unsigned j = 0; j < results; ++j) values[count + j] = (Value){0};
    }
#endif
    if (owner->last) owner->last->after = task;
    else owner->first = task;
    owner->last = task;
    ++pool->active;
    sim_ready(pool, task);
    *handle = (uintptr_t)task;
    rt_sim_point(s, UINT32_MAX - 1);
    return OK;
}

#ifndef QS_SIM_NATIVE_OUTCOMES
int rt_sim_spawn_raw(State *s, uint64_t *handle, Value *args, Entry entry, unsigned layout, unsigned stack) {
    return sim_spawn(s, handle, args, (SimEntry){.value = entry}, layout, stack, false, false, false);
}
#endif

int rt_sim_spawn_words_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout, unsigned stack) {
    return sim_spawn(s, handle, args, (SimEntry){.word = entry}, layout, stack, true, false, false SIM_DEFAULT_OUTCOME);
}

int rt_sim_spawn_typed_words_raw(State *s, uint64_t *handle, const uint64_t *args,
                                 const ThreadResultEntry *entry, unsigned layout, unsigned stack) {
    return sim_spawn(s, handle, args, (SimEntry){.typed = entry}, layout, stack, true, true, false SIM_DEFAULT_OUTCOME);
}

#ifdef QS_SIM_NATIVE_OUTCOMES
int rt_sim_spawn_native_outcome_raw(State *s, uint64_t *handle, const uint64_t *args,
                                    const NativeDiagnosticEntry *entry, unsigned layout, unsigned stack) {
    if (!entry || !entry->plan || !entry->entry) return failure(s, E_DENIED);
    return sim_spawn(s, handle, args, (SimEntry){.word = (WordEntry)entry->entry}, layout, stack, true, false, false, entry->plan);
}

int rt_sim_spawn_native_owned_text_outcome_raw(State *s, uint64_t *handle, const uint64_t *args,
                                               const NativeDiagnosticEntry *entry, unsigned layout, unsigned stack) {
    if (!entry || !entry->entry || !entry->plan || entry->plan->success_drop_kind != NATIVE_DIAGNOSTIC_DROP_TEXT)
        return failure(s, E_DENIED);
    ThreadResultEntry result = {(WordEntry)entry->entry, rt_task_transfer_unique_text};
    return sim_spawn(s, handle, args, (SimEntry){.typed = &result}, layout, stack, true, true, false, entry->plan);
}

int rt_sim_spawn_native_owned_list_outcome_raw(State *s, uint64_t *handle, const uint64_t *args,
                                               const NativeDiagnosticEntry *entry, unsigned layout, unsigned stack) {
    if (!entry || !entry->entry || !entry->plan || entry->plan->success_drop_kind != NATIVE_DIAGNOSTIC_DROP_LIST)
        return failure(s, E_DENIED);
    ThreadResultEntry result = {(WordEntry)entry->entry, rt_thread_transfer_unique_list};
    return sim_spawn(s, handle, args, (SimEntry){.typed = &result}, layout, stack, true, true, false, entry->plan);
}
int rt_sim_spawn_native_header_outcome_raw(State *s,uint64_t *handle,const uint64_t *args,
                                            const NativeHeaderResultEntry *entry,unsigned layout,unsigned stack) {
    if (!entry || !entry->entry || !entry->plan || !entry->transfer || !native_header_success(entry->plan) ||
        entry->plan->register_result || task_result_count(layout,true)!=2) return failure(s,E_DENIED);
    ThreadResultEntry result={(WordEntry)entry->entry,entry->transfer};
    return sim_spawn(s,handle,args,(SimEntry){.typed=&result},layout,stack,true,true,false,entry->plan);
}
#endif

static int sim_await_object(State *s, void *out, SimTask *task SIM_TARGET_PARAM) {
    Simulation *pool = s->simulation;
    SimTask *parent = pool->current;
    if (task->phase != SIM_DONE) {
        sim_pause(pool, parent, SIM_WAITING);
        parent->waiting = task;
        rt_sim_point(s, UINT32_MAX - 2);
        parent->waiting = NULL;
    }
    if (task->before) task->before->after = task->after;
    else task->owner->first = task->after;
    if (task->after) task->after->before = task->before;
    else task->owner->last = task->before;
    Diagnostic error = task->context.error;
#ifndef QS_SIM_NATIVE_OUTCOMES
    if (task->words)
#endif
    {
        if (task->typed) sim_result_transfer(task)(error.tag ? NULL : out, sim_words(task) + task->arguments);
        else if (out && !error.tag) {
            const uint64_t *results = sim_words(task) + task->arguments;
            uint64_t *output = out;
            for (unsigned j = 0; j < task->results; ++j) output[j] = results[j];
        }
    }
#ifndef QS_SIM_NATIVE_OUTCOMES
    else {
        Value *values = sim_values(task), *output = out;
        for (unsigned j = 0; j < task->arguments; ++j) release(values[j]);
        for (unsigned j = 0; j < task->results; ++j) {
            Value result = values[task->arguments + j];
            if (output && !error.tag) replace(output + j, result);
            else release(result);
        }
    }
#endif
    if (error.tag) {
#ifdef QS_SIM_NATIVE_OUTCOMES
        if (!copy_native_reason(&error.reason, target ? target->primary : NULL, target ? target->primary_bytes : 0) ||
            !copy_native_reason(&task->context.secondary.reason, target ? target->secondary : NULL,
                               target ? target->secondary_bytes : 0)) {
            release_reason_payload(&error.reason);
            release_reason_payload(&task->context.secondary.reason);
            reclaim_local(allocation_of_payload(task));
            return failure(s, E_DENIED);
        }
#endif
        s->tag = error.tag;
        s->problem = error.problem;
        s->line = error.line;
        replace_reason_payload(&s->reason, error.reason);
        release_reason_payload(&s->secondary.reason);
        s->secondary = task->context.secondary;
    } else {
        release_reason_payload(&error.reason);
        release_reason_payload(&task->context.secondary.reason);
    }
    reclaim_local(allocation_of_payload(task));
    return (int)s->tag;
}

#ifdef QS_SIM_NATIVE_OUTCOMES
int rt_sim_await_native_outcome_raw(State *s, uint64_t *out, uint64_t *handle,
                                    const NativeDiagnosticTarget *target, unsigned count) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || !task->words || !task->outcome || task->results != count)
        return failure(s, E_DENIED);
    int status = sim_await_object(s, out, task, target);
    *handle = 0;
    return status;
}
#else
int rt_sim_await_raw(State *s, Value *out, uint64_t *handle) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || task->words) return failure(s, E_DENIED);
    int status = sim_await_object(s, out, task SIM_DEFAULT_TARGET);
    *handle = 0;
    return status;
}
#endif

int rt_sim_await_packet_raw(State *s, uint64_t *out, uint64_t *handle, unsigned count) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || !task->words || task->typed || task->results != count)
        return failure(s, E_DENIED);
    int status = sim_await_object(s, out, task SIM_DEFAULT_TARGET);
    *handle = 0;
    return status;
}

int rt_sim_await_unique_text_raw(State *s, unsigned char **out, uint64_t *handle) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || !task->words || !task->typed)
        return failure(s, E_DENIED);
    int status = sim_await_object(s, out, task SIM_DEFAULT_TARGET);
    *handle = 0;
    return status;
}

TaskWord rt_sim_await_word_raw(State *s, uint64_t *handle) {
    uint64_t bits = 0;
    unsigned status = (unsigned)rt_sim_await_packet_raw(s, &bits, handle, 1);
    return (TaskWord){bits, status};
}

static inline uint64_t sim_thread_limit(State *s, uint64_t layout, const ThreadOptions *options) {
    if (!s->simulation) { failure(s, E_DENIED); return 0; }
    uint64_t limit = layout >> 32;
    if (options) {
        if (options->name_bytes >= 16) { failure(s, E_LONG); return 0; }
        for (uint64_t j = 0; j < options->name_bytes; ++j)
            if (!options->name[j]) { failure(s, E_ENCODING); return 0; }
        if (options->stack) limit = options->stack;
        uint64_t core = options->core;
        if (core != (UINT64_C(1) << 32) && core >= s->simulation->lanes) { failure(s, E_DENIED); return 0; }
    }
    if (!limit || limit > MAX_STACK) { failure(s, E_MEMORY); return 0; }
    return limit;
}

int rt_sim_start(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout, const ThreadOptions *options) {
    uint64_t limit = sim_thread_limit(s, layout, options);
    if (!limit) return (int)s->tag;
    bool words = ((unsigned)layout & TASK_WORDS) != 0;
    bool typed = words && ((unsigned)layout & TASK_STATE);
    return sim_spawn(s, handle, args, entry, (unsigned)layout & ~TASK_WORDS, (unsigned)limit, words, typed, true SIM_DEFAULT_OUTCOME);
}

int rt_sim_join(State *s, void *out, uint64_t *handle) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current) return failure(s, E_DENIED);
    unsigned line = s->line;
    int status = sim_await_object(s, out, task SIM_DEFAULT_TARGET);
    *handle = 0;
    if (status != PANIC) return status;
    s->line = line;
    release_reason_payload(&s->secondary.reason);
    s->secondary = (Diagnostic){0};
    return failure(s, E_PANICKED);
}

#ifdef QS_SIM_NATIVE_OUTCOMES
int rt_sim_thread_start_native_outcome_words(State *s, uint64_t *handle, const uint64_t *args,
                                            const NativeDiagnosticEntry *entry, uint64_t layout,
                                            const ThreadOptions *options) {
    uint64_t limit = sim_thread_limit(s, layout, options);
    if (!limit) return (int)s->tag;
    if (!entry || !entry->entry || !entry->plan) return failure(s, E_DENIED);
    return sim_spawn(s, handle, args, (SimEntry){.word = (WordEntry)entry->entry},
                     (unsigned)layout & ~TASK_WORDS, (unsigned)limit, true, false, true, entry->plan);
}

int rt_sim_thread_start_native_owned_text_outcome_words(State *s, uint64_t *handle, const uint64_t *args,
                                                       const NativeDiagnosticEntry *entry, uint64_t layout,
                                                       const ThreadOptions *options) {
    uint64_t limit = sim_thread_limit(s, layout, options);
    if (!limit) return (int)s->tag;
    if (!entry || !entry->entry || !entry->plan || entry->plan->success_drop_kind != NATIVE_DIAGNOSTIC_DROP_TEXT)
        return failure(s, E_DENIED);
    ThreadResultEntry result = {(WordEntry)entry->entry, rt_task_transfer_unique_text};
    return sim_spawn(s, handle, args, (SimEntry){.typed = &result}, (unsigned)layout & ~TASK_WORDS,
                     (unsigned)limit, true, true, true, entry->plan);
}

int rt_sim_thread_start_native_owned_list_outcome_words(State *s, uint64_t *handle, const uint64_t *args,
                                                       const NativeDiagnosticEntry *entry, uint64_t layout,
                                                       const ThreadOptions *options) {
    uint64_t limit = sim_thread_limit(s, layout, options);
    if (!limit) return (int)s->tag;
    if (!entry || !entry->entry || !entry->plan || entry->plan->success_drop_kind != NATIVE_DIAGNOSTIC_DROP_LIST)
        return failure(s, E_DENIED);
    ThreadResultEntry result = {(WordEntry)entry->entry, rt_thread_transfer_unique_list};
    return sim_spawn(s, handle, args, (SimEntry){.typed = &result}, (unsigned)layout & ~TASK_WORDS,
                     (unsigned)limit, true, true, true, entry->plan);
}

int rt_sim_thread_start_native_header_outcome_words(State *s,uint64_t *handle,const uint64_t *args,
                                                     const NativeHeaderResultEntry *entry,uint64_t layout,
                                                     const ThreadOptions *options) {
    uint64_t limit=sim_thread_limit(s,layout,options);
    if (!limit) return (int)s->tag;
    if (!entry || !entry->entry || !entry->plan || !entry->transfer || !native_header_success(entry->plan) ||
        entry->plan->register_result || task_result_count((unsigned)layout & ~TASK_WORDS,true)!=2) return failure(s,E_DENIED);
    ThreadResultEntry result={(WordEntry)entry->entry,entry->transfer};
    return sim_spawn(s,handle,args,(SimEntry){.typed=&result},(unsigned)layout & ~TASK_WORDS,
                     (unsigned)limit,true,true,true,entry->plan);
}

int rt_sim_thread_join_native_outcome_words(State *s, uint64_t *out, uint64_t *handle,
                                           const NativeDiagnosticTarget *target) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || !task->outcome) return failure(s, E_DENIED);
    unsigned line = s->line;
    int status = sim_await_object(s, out, task, target);
    *handle = 0;
    if (status != PANIC) return status;
    s->line = line;
    release_reason_payload(&s->secondary.reason);
    s->secondary = (Diagnostic){0};
    return failure(s, E_PANICKED);
}
#endif
