#include "sim.h"
#include "pages.h"
#include "task_layout.h"
#ifdef QS_ASAN
#include <sanitizer/common_interface_defs.h>
#endif

enum {
    SIM_READY, SIM_SLEEPING, SIM_WAITING, SIM_DONE,
    SIM_OVERHEAD = STACK_RECOVERY + 2 * STACK_GRANULE, SIM_LOCAL = 8
};

typedef struct SimTask SimTask;

typedef union { Entry value; WordEntry word; } SimEntry;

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
    bool words;
    unsigned arguments, results, index, mapped;
    void *mapping, *sp;
    SimEntry entry;
    SimTask *parent, *waiting;
    SimTask *first, *last, *before, *after;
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

static int sim_await_object(State *s, void *out, SimTask *task);

static void sim_drain(State *s, SimTask *task) {
    while (task->first) {
        SimTask *child = task->first;
        if (s->tag) {
            CleanupState saved;
            begin_cleanup(s, &saved);
            int status = sim_await_object(s, NULL, child);
            end_cleanup(s, &saved, status);
        } else sim_await_object(s, NULL, child);
    }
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
    if (task->words) {
        uint64_t *arguments = (uint64_t *)(void *)(task + 1);
        task->entry.word(s, arguments + task->arguments, arguments);
    } else {
        Value *arguments = sim_values(task);
        task->entry.value(s, arguments + task->arguments, arguments);
    }
    sim_drain(s, task);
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
    for (SimTask *task = parent->first; task; task = task->after) {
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

static int finish_simulation(State *s, Simulation *pool) {
    sim_drain(s, &pool->root);
    s->finish_budget_tasks = pool->outer_budget_tasks;
    s->simulation = NULL;
    if (pool->queues) reclaim_local(pool->queues);
    reclaim_local(allocation_of_payload(pool));
    return (int)s->tag;
}

static int sim_close(State *s, Value *out, Value *opaque) {
    (void)out;
    return finish_simulation(s, (Simulation *)(void *)opaque);
}

int rt_sim_open(State *s, Duty *node, uint64_t count, uint64_t schema, unsigned slot) {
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
    sim_ready(pool, &pool->root);
    s->simulation = pool;
    s->finish_budget_tasks = sim_finish_budget;
    rt_track(s, node, pool, sim_close);
    return OK;
}

int rt_sim_close(State *s, Duty *node) {
    Simulation *pool = node->payload;
    rt_consume(s, node);
    return finish_simulation(s, pool);
}

static inline __attribute__((always_inline)) int sim_spawn(State *s, uint64_t *handle, const void *args, SimEntry entry,
                                                              unsigned layout, unsigned stack, bool words) {
    Simulation *pool = s->simulation;
    unsigned count = task_argument_count(layout), results = words ? task_result_count(layout, true) : (layout & ~TASK_STATE) >> 16;
    if (!pool || s->region || s->authority || s->request || !(words ? entry.word != NULL : entry.value != NULL) ||
        pool->created == UINT32_MAX || count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value) ||
        (words && (!results || results > TASK_MAX_WORD_CELLS)))
        return failure(s, E_DENIED);
    if (!sim_reserve(pool)) return failure(s, E_MEMORY);
    Allocation *storage = acquire_unique(s, sizeof(SimTask) + task_payload_bytes(count, results, words));
    if (!storage) return failure(s, E_MEMORY);
    SimTask *task = (SimTask *)(void *)storage->data;
    SimTask *parent = pool->current;
    *task = (SimTask){.parent = parent, .entry = entry, .arguments = count, .results = results, .words = words,
                      .before = parent->last, .lent = s->budget};
    task->context = (Activation){.limit = s->limit, .budget = s->budget, .placement = s->placement,
                                 .error.line = s->line};
    if (!sim_stack(s, task, stack)) {
        reclaim_local(storage);
        return failure(s, E_MEMORY);
    }
    task->id = ++pool->created;
    trial_launched(pool->trial, pool->created);
    if (words) {
        uint64_t *values = (uint64_t *)(void *)(task + 1);
        const uint64_t *input = args;
        for (unsigned j = 0; j < count; ++j) values[j] = input[j];
        for (unsigned j = 0; j < results; ++j) values[count + j] = 0;
    } else {
        Value *values = sim_values(task);
        const Value *input = args;
        for (unsigned j = 0; j < count; ++j) values[j] = retain(input[j]);
        for (unsigned j = 0; j < results; ++j) values[count + j] = (Value){0};
    }
    if (parent->last) parent->last->after = task;
    else parent->first = task;
    parent->last = task;
    ++pool->active;
    sim_ready(pool, task);
    *handle = (uintptr_t)task;
    sim_point(s, UINT32_MAX - 1);
    return OK;
}

int rt_sim_spawn_raw(State *s, uint64_t *handle, Value *args, Entry entry, unsigned layout, unsigned stack) {
    return sim_spawn(s, handle, args, (SimEntry){.value = entry}, layout, stack, false);
}

int rt_sim_spawn_words_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout, unsigned stack) {
    return sim_spawn(s, handle, args, (SimEntry){.word = entry}, layout, stack, true);
}

static int sim_await_object(State *s, void *out, SimTask *task) {
    Simulation *pool = s->simulation;
    SimTask *parent = pool->current;
    if (task->phase != SIM_DONE) {
        sim_pause(pool, parent, SIM_WAITING);
        parent->waiting = task;
        sim_point(s, UINT32_MAX - 2);
        parent->waiting = NULL;
    }
    if (task->before) task->before->after = task->after;
    else parent->first = task->after;
    if (task->after) task->after->before = task->before;
    else parent->last = task->before;
    Diagnostic error = task->context.error;
    if (task->words) {
        if (out && !error.tag) {
            const uint64_t *results = (uint64_t *)(void *)(task + 1) + task->arguments;
            uint64_t *output = out;
            for (unsigned j = 0; j < task->results; ++j) output[j] = results[j];
        }
    } else {
        Value *values = sim_values(task), *output = out;
        for (unsigned j = 0; j < task->arguments; ++j) release(values[j]);
        for (unsigned j = 0; j < task->results; ++j) {
            Value result = values[task->arguments + j];
            if (output && !error.tag) replace(output + j, result);
            else release(result);
        }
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
    reclaim_local(allocation_of_payload(task));
    return (int)s->tag;
}

int rt_sim_await_raw(State *s, Value *out, uint64_t *handle) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || task->words) return failure(s, E_DENIED);
    int status = sim_await_object(s, out, task);
    *handle = 0;
    return status;
}

int rt_sim_await_packet_raw(State *s, uint64_t *out, uint64_t *handle, unsigned count) {
    Simulation *pool = s->simulation;
    SimTask *task = (SimTask *)(uintptr_t)*handle;
    if (!pool || !task || task->parent != pool->current || !task->words || task->results != count)
        return failure(s, E_DENIED);
    int status = sim_await_object(s, out, task);
    *handle = 0;
    return status;
}

TaskWord rt_sim_await_word_raw(State *s, uint64_t *handle) {
    uint64_t bits = 0;
    unsigned status = (unsigned)rt_sim_await_packet_raw(s, &bits, handle, 1);
    return (TaskWord){bits, status};
}

int rt_sim_start(State *s, Value *handle, Value *args, Entry entry, uint64_t layout, const Value *options) {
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
    uint64_t raw = 0;
    int status = rt_sim_spawn_raw(s, &raw, args, entry, (unsigned)layout, (unsigned)limit);
    if (!status) *handle = number(raw);
    return status;
}

static inline __attribute__((always_inline)) int join_sim_thread(State *s, Value *out, uint64_t *handle) {
    unsigned line = s->line;
    int status = rt_sim_await_raw(s, out, handle);
    if (status != PANIC) return status;
    s->line = line;
    release_reason_payload(&s->secondary.reason);
    s->secondary = (Diagnostic){0};
    return failure(s, E_PANICKED);
}

int rt_sim_join_raw(State *s, Value *out, uint64_t *handle) {
    return join_sim_thread(s, out, handle);
}

int rt_sim_join(State *s, Value *out, Value *handle) {
    int status = join_sim_thread(s, out, &handle->bits);
    if (!handle->bits) *handle = (Value){0};
    return status;
}
