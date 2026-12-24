#include "sim.h"
#include "outcome_worker.h"
#ifdef QS_ASAN
#include <sanitizer/common_interface_defs.h>
#endif

enum {
    SIM_READY, SIM_SLEEPING, SIM_WAITING, SIM_DONE,
    SIM_OVERHEAD = STACK_RECOVERY + 2 * STACK_GRANULE, SIM_LOCAL = 8
};

typedef struct SimTask SimTask;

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

/* The tasks that a scheduler's block or a worker's body waits for at its end. */
typedef struct SimScope SimScope;
struct SimScope {
    SimTask *first, *last;
    SimScope *outer;
    Allocation *storage;
};

struct SimTask {
    uint64_t link; // Next worker of a thread.scope, written by rt_group_add.
    uint64_t wake;
    unsigned id, phase, arguments, results, index, mapped;
    Allocation *storage;
    void *mapping, *sp;
    Entry entry;
    SimTask *parent, *waiting;
    SimTask *before, *after;
    SimScope *owner, *scope, body; // Listed in owner. Its own tasks go to scope, the innermost open block.
    WorkBudget *lent;
    WorkerOutcome *outcome;
    Activation context;
#ifdef QS_ASAN
    void *fake_stack;
    const void *bottom;
    size_t size;
#endif
};

struct Simulation {
    SimTask root;
    SimTask *current, *retired;
    SimTask *local[2 * SIM_LOCAL], **ready, **timers;
    Allocation *storage, *queues;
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

static int take_task(State *s, Value *out, Value *handle);

static void sim_drain(State *s, SimScope *scope, Delivery *to) {
    while (scope->first) settle(s, (uintptr_t)scope->first, take_task, to);
}

static bool sim_reserve(Simulation *pool) {
    if (pool->active < pool->capacity) return true;
    if (pool->capacity >= THREAD_CORES) return false;
    unsigned capacity = pool->capacity * 2;
    Allocation *queues = acquire(pool->state, 2 * capacity * sizeof(SimTask *));
    if (!queues) return false;
    SimTask **ready = (SimTask **)(void *)queues->data;
    move_bytes(ready, pool->ready, pool->running * sizeof(SimTask *));
    move_bytes(ready + capacity, pool->timers, pool->sleeping * sizeof(SimTask *));
    release((Value){.owner = pool->queues});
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

void sim_point(State *s, unsigned site) {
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

void sim_sleep(State *s, unsigned site, uint64_t until) {
    Simulation *pool = s->simulation;
    if (until > *pool->clock) {
        sim_pause(pool, pool->current, SIM_SLEEPING);
        pool->current->wake = until;
        sim_timer(pool, pool->current);
    }
    sim_point(s, site);
}

static Value *sim_values(SimTask *task) {
    return (Value *)(void *)(task + 1);
}

static _Noreturn void sim_run(Simulation *pool) {
    sim_reclaim(pool);
    State *s = pool->state;
    SimTask *task = pool->current;
    Value *arguments = sim_values(task);
    Value *results = arguments + task->arguments;
    Delivery to = run_task(s, task->entry, results, arguments, task->outcome);
    sim_drain(s, &task->body, &to);
    if (task->outcome) task->outcome->status = to.status;
    sim_pause(pool, task, SIM_DONE);
    if (task->parent->waiting == task) sim_ready(pool, task->parent);
    pool->retired = task;
    sim_point(s, UINT32_MAX);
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
    for (SimScope *scope = parent->scope; scope; scope = scope->outer) {
        for (SimTask *task = scope->first; task; task = task->after) {
            if (task->lent != budget) continue;
            if (task->phase != SIM_DONE) {
                sim_pause(pool, parent, SIM_WAITING);
                parent->waiting = task;
                sim_point(s, UINT32_MAX - 2);
                parent->waiting = NULL;
            }
            task->lent = NULL;
        }
    }
}

static int sim_close(State *s, uint64_t *handle, Delivery *to) {
    Simulation *pool = s->simulation;
    SimScope *scope = (SimScope *)(uintptr_t)*handle;
    *handle = 0;
    sim_drain(s, scope, to);
    if (scope->outer) {
        pool->current->scope = scope->outer;
        reclaim(scope->storage);
        return (int)s->tag;
    }
    s->finish_budget_tasks = pool->outer_budget_tasks;
    s->simulation = NULL;
    release((Value){.owner = pool->queues});
    reclaim(pool->storage);
    return (int)s->tag;
}

static int sim_finish(State *s, Value *out, Value *handle) {
    (void)out;
    return sim_close(s, &handle->bits, &(Delivery){.kept = &handle->bits});
}

int rt_sim_open(State *s, Value *handle, Value *count, Value *node, uint64_t schema, unsigned slot) {
    if (s->simulation || !count->bits || count->bits > THREAD_CORES || s->region || s->authority || s->request)
        return failure(s, E_DENIED);
    Allocation *storage = acquire(s, sizeof(Simulation));
    if (!storage) return failure(s, E_MEMORY);
    Simulation *pool = (Simulation *)(void *)storage->data;
    Trial *trial = (Trial *)s->targets[slot];
    *pool = (Simulation){.state = s, .trial = trial, .clock = trial_clock(trial), .site = (unsigned)schema,
                         .lanes = (unsigned)count->bits, .storage = storage, .current = &pool->root, .active = 1,
                         .ready = pool->local, .timers = pool->local + SIM_LOCAL, .capacity = SIM_LOCAL,
                         .outer_budget_tasks = s->finish_budget_tasks};
    pool->root.scope = &pool->root.body;
    sim_ready(pool, &pool->root);
    s->simulation = pool;
    s->finish_budget_tasks = sim_finish_budget;
    *handle = number((uintptr_t)pool->root.scope);
    rt_track(s, node, handle, sim_finish);
    return OK;
}

/* A block that would install another scheduler keeps this one, and still
 * ends only when its own tasks have. */
int rt_sim_enter(State *s, Value *handle, Value *count, Value *node) {
    Simulation *pool = s->simulation;
    if (!pool || !count->bits || count->bits > THREAD_CORES || s->region || s->authority || s->request)
        return failure(s, E_DENIED);
    Allocation *storage = acquire(s, sizeof(SimScope));
    if (!storage) return failure(s, E_MEMORY);
    SimScope *scope = (SimScope *)(void *)storage->data;
    *scope = (SimScope){.outer = pool->current->scope, .storage = storage};
    pool->current->scope = scope;
    *handle = number((uintptr_t)scope);
    rt_track(s, node, handle, sim_finish);
    return OK;
}

int rt_sim_close(State *s, Value *handle, Value *node) {
    rt_consume(s, node);
    return sim_close(s, &handle->bits, &(Delivery){0});
}

uint64_t rt_sim_close_outcome(State *s, uint64_t *handle, Value *node, unsigned bytes, unsigned char *payload) {
    rt_consume(s, node);
    Delivery to = {.payload = payload, .bytes = bytes};
    sim_close(s, handle, &to);
    return typed_failure(to.status) ? to.status : s->tag;
}

static int spawn(State *s, uint64_t *handle, Value *args, Entry entry, unsigned layout, unsigned stack,
                 const WorkerPlan *plan, bool thread) {
    Simulation *pool = s->simulation;
    unsigned count = layout & UINT16_MAX, results = (layout & ~TASK_STATE) >> 16;
    if (!pool || s->region || s->authority || s->request || !entry || pool->created == UINT32_MAX ||
        count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value))
        return failure(s, E_DENIED);
    if (!sim_reserve(pool)) return failure(s, E_MEMORY);
    size_t bytes = sizeof(SimTask) + (count + results) * sizeof(Value);
    Allocation *storage = acquire(s, bytes + (plan ? sizeof(WorkerOutcome) + plan->bytes : 0));
    if (!storage) return failure(s, E_MEMORY);
    SimTask *task = (SimTask *)(void *)storage->data;
    SimTask *parent = pool->current;
    SimScope *owner = thread ? &parent->body : parent->scope; // A scheduler's block does not join threads.
    *task = (SimTask){.parent = parent, .entry = entry, .arguments = count, .results = results,
                      .storage = storage, .before = owner->last, .owner = owner, .scope = &task->body,
                      .lent = s->budget};
    task->context = (Activation){.limit = s->limit, .budget = s->budget, .placement = s->placement,
                                 .error.line = s->line};
    if (!sim_stack(s, task, stack)) {
        release((Value){.owner = storage});
        return failure(s, E_MEMORY);
    }
    task->id = ++pool->created;
    trial_launched(pool->trial, pool->created);
    Value *values = sim_values(task);
    for (unsigned j = 0; j < count; ++j) values[j] = retain(args[j]);
    for (unsigned j = 0; j < results; ++j) values[count + j] = (Value){0};
    if (plan) {
        task->outcome = (WorkerOutcome *)(void *)(values + count + results);
        task->outcome->plan = plan;
        task->outcome->storage = storage;
        task->outcome->status = OUTCOME_OK_TAG;
    }
    if (owner->last) owner->last->after = task;
    else owner->first = task;
    owner->last = task;
    ++pool->active;
    sim_ready(pool, task);
    *handle = (uintptr_t)task;
    sim_point(s, UINT32_MAX - 1);
    return OK;
}

int rt_sim_spawn(State *s, Value *handle, Value *args, Entry entry, unsigned layout, unsigned stack) {
    return spawn(s, &handle->bits, args, entry, layout, stack, NULL, false);
}

int rt_sim_spawn_outcome(State *s, uint64_t *handle, Value *args, Entry entry, const WorkerPlan *plan) {
    return spawn(s, handle, args, entry, (unsigned)plan->layout, (unsigned)(plan->layout >> 32), plan, false);
}

static SimTask *finish_task(State *s, Value *out, uint64_t *handle) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    *handle = 0;
    if (!pool || !task || task->parent != pool->current) {
        failure(s, E_DENIED);
        return NULL;
    }
    SimTask *parent = pool->current;
    if (task->phase != SIM_DONE) {
        sim_pause(pool, parent, SIM_WAITING);
        parent->waiting = task;
        sim_point(s, UINT32_MAX - 2);
        parent->waiting = NULL;
    }
    if (task->before) task->before->after = task->after;
    else task->owner->first = task->after;
    if (task->after) task->after->before = task->before;
    else task->owner->last = task->before;
    Value *values = sim_values(task);
    Diagnostic error = task->context.error;
    for (unsigned j = 0; j < task->arguments; ++j) release(values[j]);
    for (unsigned j = 0; j < task->results; ++j) {
        Value result = values[task->arguments + j];
        if (out && !error.tag) replace(out + j, result);
        else release(result);
    }
    if (error.tag) {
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
    return task;
}

static int take_task(State *s, Value *out, Value *handle) {
    SimTask *task = finish_task(s, out, &handle->bits);
    if (!task) return (int)s->tag;
    return arrive(s, &handle->bits, task->storage, task->outcome);
}

static uint64_t await_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload, bool joins) {
    SimTask *task = finish_task(s, out, handle);
    uint64_t status = s->tag;
    if (!task) return status;
    WorkerOutcome *failed = failed_outcome(task->outcome);
    if (failed && payload && !(joins && status == PANIC)) {
        move_bytes(payload, failed->payload, bytes);
        status = failed->status;
    } else if (failed) s->reason = discard_outcome(failed);
    reclaim(task->storage);
    return status;
}

int rt_sim_await(State *s, Value *out, Value *handle) {
    return (int)await_outcome(s, out, &handle->bits, 0, NULL, false);
}

uint64_t rt_sim_await_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload) {
    return await_outcome(s, out, handle, bytes, payload, false);
}

static int start(State *s, uint64_t *handle, Value *args, Entry entry, uint64_t layout, const Value *options,
                 const WorkerPlan *plan) {
    if (!s->simulation) return failure(s, E_DENIED);
    uint64_t limit = layout >> 32;
    if (options) {
        Value name = options[0];
        if ((uint64_t)name.length >= 16) return failure(s, E_LONG);
        for (int64_t j = 0; j < name.length; ++j)
            if (!unit(name, j)) return failure(s, E_ENCODING);
        if (options[1].bits) limit = options[1].bits;
        uint64_t core = options[2].bits;
        if (core != (UINT64_C(1) << 32) && core >= s->simulation->lanes) return failure(s, E_DENIED);
    }
    if (!limit || limit > MAX_STACK) return failure(s, E_MEMORY);
    return spawn(s, handle, args, entry, (unsigned)layout, (unsigned)limit, plan, true);
}

int rt_sim_start(State *s, Value *handle, Value *args, Entry entry, uint64_t layout, const Value *options) {
    return start(s, &handle->bits, args, entry, layout, options, NULL);
}

int rt_sim_start_outcome(State *s, uint64_t *handle, Value *args, Entry entry, const WorkerPlan *plan,
                         const Value *options) {
    return start(s, handle, args, entry, plan->layout, options, plan);
}

uint64_t rt_sim_join_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload) {
    unsigned line = s->line;
    uint64_t status = await_outcome(s, out, handle, bytes, payload, true);
    if (status != PANIC) return status;
    s->line = line;
    release_reason_payload(&s->secondary.reason);
    s->secondary = (Diagnostic){0};
    return (unsigned)failure(s, E_PANICKED);
}

int rt_sim_join(State *s, Value *out, Value *handle) {
    return (int)rt_sim_join_outcome(s, out, &handle->bits, 0, NULL);
}
