#include "pages.h"
#include "native_machine.h"
#include "task_layout.h"
#include "task_reason.h"
#ifdef QS_TASK_OUTCOMES
#include "outcome_worker.h"
#endif

typedef struct Task Task;
typedef struct Scheduler Scheduler;
typedef struct TaskLane TaskLane;

typedef struct TaskScope {
    Scheduler *pool;
    Task *first, *last;
    unsigned lane;
} TaskScope;

struct Scheduler {
    Allocation *storage;
    TaskScope scope, *outer;
    unsigned workers;
#ifdef QS_THREADS
    unsigned active, epoch, closing, waiting;
    TaskLane *lanes;
    void (*outer_budget_tasks)(State *, WorkBudget *);
#endif
};

#ifdef QS_TASK_WORD_PACKETS
typedef struct {
    unsigned tag, line, problem;
    bool more;
} TaskDiagnostic;
_Static_assert(sizeof(TaskDiagnostic) + sizeof(ReasonPayload) == sizeof(Diagnostic), "compact task diagnostic");
#else
typedef Diagnostic TaskDiagnostic;
#endif

struct Task {
    Allocation *storage;
    Task *previous, *next;
    TaskScope *scope;
    Entry entry;
#ifdef QS_TASK_OUTCOMES
    WorkerOutcome *outcome; // At the end of the packet, for a worker with typed failures.
#endif
    TaskDiagnostic error, secondary;
    unsigned line, arguments;
#ifndef QS_TASK_WORD_ONLY
    unsigned results;
#endif
#ifdef QS_NUMA
    unsigned policy;
#endif
#ifdef QS_THREADS
    Task *left, *right;
    TaskLane *queue;
    State *transfer;
    unsigned phase, budgeted;
#endif
    Value values[];
};

#ifdef QS_TASK_WORD_PACKETS
static inline bool task_words(const Task *task) {
#ifdef QS_TASK_WORD_ONLY
    (void)task;
    return true;
#else
    return (task->arguments & TASK_WORDS) != 0;
#endif
}

static inline unsigned task_results(const Task *task) {
#ifdef QS_TASK_WORD_ONLY
    (void)task;
    return 1;
#else
    return task->results;
#endif
}

static inline Value *task_result_address(Task *task) {
#ifdef QS_TASK_CODES_ONLY
    return (Value *)(void *)((unsigned char *)task->values + task->arguments);
#elif defined(QS_TASK_HEADERS_ONLY)
    return (Value *)(void *)((unsigned char *)task->values + (task->arguments & ~TASK_ARGUMENT_REASON_HEADERS));
#elif defined(QS_TASK_NO_HEADERS)
    return (Value *)(void *)((unsigned char *)task->values +
                            (task->arguments & ~(TASK_WORDS | TASK_ARGUMENT_REASON_VALUES)));
#else
    return (Value *)(void *)((unsigned char *)task->values + task_argument_bytes(task->arguments));
#endif
}

static inline uint64_t *task_result_word(Task *task) {
    return (uint64_t *)(void *)task_result_address(task);
}

static inline unsigned char *task_reason_payload(Task *task) {
    return (unsigned char *)task_result_address(task) + task_payload_bytes(0, task_results(task), task_words(task));
}

static inline ReasonPayload *task_reason_texts(Task *task) {
#if defined(QS_TASK_CODES_ONLY) || defined(QS_TASK_HEADERS_ONLY)
    (void)task;
    return NULL;
#else
    if (!(task->arguments & TASK_ARGUMENT_REASON_VALUES)) return NULL;
    return (ReasonPayload *)(void *)task_reason_payload(task);
#endif
}

static inline const unsigned char **task_reason_headers(Task *task) {
#if defined(QS_TASK_CODES_ONLY) || defined(QS_TASK_NO_HEADERS)
    (void)task;
    return NULL;
#else
    if (!(task->arguments & TASK_ARGUMENT_REASON_HEADERS)) return NULL;
    return (const unsigned char **)(void *)task_reason_payload(task);
#endif
}

static void capture_task_diagnostic(Task *task, State *s) {
#if !defined(QS_TASK_CODES_ONLY) && !defined(QS_TASK_NO_HEADERS)
    if (!s->tag && !s->secondary.tag) {
        if (reason_payload_owns(&s->reason)) release_reason_payload(&s->reason);
        if (reason_payload_owns(&s->secondary.reason)) release_reason_payload(&s->secondary.reason);
        return;
    }
#endif
    task->error = (TaskDiagnostic){s->tag, s->line, s->problem, false};
    task->secondary = (TaskDiagnostic){s->secondary.tag, s->secondary.line, s->secondary.problem,
                                     s->secondary.more};
    ReasonPayload *reasons = task_reason_texts(task);
    if (reasons) {
        reasons[0] = s->reason;
        reasons[1] = s->secondary.reason;
        return;
    }
    const unsigned char **headers = task_reason_headers(task);
    if (headers) {
        if (capture_reason_header(s->problem, s->reason, headers) &&
            capture_reason_header(s->secondary.problem, s->secondary.reason, headers + 1)) return;
        headers[0] = headers[1] = NULL;
    } else if (!custom_reason(s->problem) && !custom_reason(s->secondary.problem) &&
               !reason_payload_owns(&s->reason) && !reason_payload_owns(&s->secondary.reason)) return;
    release_reason_payload(&s->reason);
    release_reason_payload(&s->secondary.reason);
    task->error = (TaskDiagnostic){ERROR, s->line, E_DENIED, false};
    task->secondary = (TaskDiagnostic){0};
}
#endif

#ifdef QS_THREADS
_Static_assert(offsetof(Task, values) == offsetof(Task, phase) + sizeof(uint64_t),
               "budget flag occupies the task header padding");

static WorkBudget **task_budget_slot(Task *task) {
#ifdef QS_TASK_WORD_PACKETS
    unsigned char *after = task_reason_payload(task);
    if (task_reason_texts(task)) after += task_reason_bytes(TASK_REASON_VALUES);
    else if (task_reason_headers(task)) after += task_reason_bytes(TASK_REASON_HEADERS);
    return (WorkBudget **)(void *)after;
#else
    return (WorkBudget **)(void *)(task->values + task->arguments + task->results);
#endif
}

static WorkBudget *task_budget(Task *task) {
    return task->budgeted ? *task_budget_slot(task) : NULL;
}
#endif

#ifdef QS_TASK_OUTCOMES
static int take_task(State *s, Value *out, Value *handle);

static void deliver_tasks(State *s, TaskScope *scope, Delivery *to) {
    while (scope->first) settle(s, (uintptr_t)scope->first, take_task, to);
}
#else
static void task_drain(State *s, TaskScope *scope) {
    while (scope->first) {
        Value task = number((uintptr_t)scope->first);
        if (s->tag) cleanup_entry(s, rt_task_await, &task);
        else rt_task_await(s, NULL, &task);
    }
}
#endif

#ifdef QS_THREADS
static void finish_budget_tasks(State *s, WorkBudget *budget);
#endif

static void task_call(State *s, Task *task, unsigned lane) {
    TaskScope *outer = s->tasks;
    TaskScope scope = {.pool = task->scope->pool, .lane = lane};
    unsigned line = s->line;
    s->line = task->line;
    s->tasks = &scope;
#ifdef QS_THREADS
    WorkBudget *outer_budget = s->budget;
    void (*outer_budget_tasks)(State *, WorkBudget *) = s->finish_budget_tasks;
    s->budget = task_budget(task);
    s->finish_budget_tasks = finish_budget_tasks;
#endif
#ifdef QS_NUMA
    PageCache *placement = s->placement;
    if (task->policy != current_cache(s)->policy) {
        if (task->policy == s->pages.policy) s->placement = NULL;
        else {
            Reason reason = E_DENIED;
            PageCache *cache = placement_cache(s, task->policy, &reason);
            if (cache) s->placement = cache;
            else failure(s, reason);
        }
    }
#endif
    if (!s->tag && !rt_stack_probe(s, TASK_RESERVE)) {
        s->stack += TASK_RESERVE;
#ifdef QS_TASK_OUTCOMES
        Delivery to = run_task(s, task->entry, task_result_address(task), task->values, task->outcome);
        deliver_tasks(s, &scope, &to);
        if (task->outcome) task->outcome->status = to.status;
#else
#ifdef QS_TASK_WORD_PACKETS
        task->entry(s, task_result_address(task), task->values);
#else
        task->entry(s, task->values + task->arguments, task->values);
#endif
        task_drain(s, &scope);
#endif
        s->stack -= TASK_RESERVE;
    }
#ifdef QS_NUMA
    s->placement = placement;
#endif
#ifdef QS_TASK_WORD_PACKETS
    capture_task_diagnostic(task, s);
#else
    task->error = (Diagnostic){s->tag, s->line, s->problem, false, s->reason};
    task->secondary = s->secondary;
#endif
    s->tasks = outer;
#ifdef QS_THREADS
    s->budget = outer_budget;
    s->finish_budget_tasks = outer_budget_tasks;
#endif
    s->line = line;
    s->tag = s->problem = 0;
    s->reason = (ReasonPayload){0};
    s->secondary = (Diagnostic){0};
}

static void task_discard(Task *task) {
#ifdef QS_TASK_WORD_PACKETS
    if (!task_words(task))
        for (unsigned i = 0; i < task_results(task); ++i) release(task_result_address(task)[i]);
    ReasonPayload *reasons = task_reason_texts(task);
    if (reasons) {
        release_reason_payload(reasons);
        release_reason_payload(reasons + 1);
    }
#ifdef QS_TASK_OUTCOMES
    WorkerOutcome *failed = failed_outcome(task->outcome);
    if (failed) {
        release_outcome_cells(failed->payload, outcome_status_owned(failed->status));
        failed->status = OUTCOME_OK_TAG;
    }
#endif
#else
    for (unsigned i = 0; i < task->results; ++i) release(task->values[task->arguments + i]);
    release_reason_payload(&task->error.reason);
    release_reason_payload(&task->secondary.reason);
#endif
}

#ifdef QS_THREADS

enum { TASK_READY, TASK_RUNNING, TASK_WAITING, TASK_DONE, LANE_ALIGNMENT = 64 };

struct TaskLane {
    _Alignas(LANE_ALIGNMENT) Scheduler *pool;
    Task *front, *back;
    unsigned lock, id;
    Value worker;
};

_Static_assert(sizeof(TaskLane) == LANE_ALIGNMENT, "task lane size");
_Static_assert(_Alignof(State) <= _Alignof(Value), "task transfer alignment");

static void task_signal(Scheduler *pool, unsigned count) {
    __atomic_add_fetch(&pool->epoch, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&pool->waiting, __ATOMIC_SEQ_CST))
        linux_call(202, (long)(uintptr_t)&pool->epoch, 129, count, 0, 0, 0);
}

static void task_queue(Task *task) {
    TaskScope *scope = task->scope;
    TaskLane *q = scope->pool->lanes + scope->lane;
    task->queue = q;
    stream_lock(&q->lock);
    task->left = q->back;
    if (q->back) q->back->right = task;
    else q->front = task;
    q->back = task;
    stream_unlock(&q->lock);
    task_signal(scope->pool, 1);
}

static void task_unlink(TaskLane *q, Task *task) {
    if (task->left) task->left->right = task->right;
    else q->front = task->right;
    if (task->right) task->right->left = task->left;
    else q->back = task->left;
    __atomic_store_n(&task->phase, TASK_RUNNING, __ATOMIC_RELAXED);
}

static bool task_claim(Task *task) {
    TaskLane *queue = task->queue;
    if (!queue) return task->entry != NULL;
    stream_lock(&queue->lock);
    bool ready = __atomic_load_n(&task->phase, __ATOMIC_RELAXED) == TASK_READY;
    if (ready) task_unlink(queue, task);
    stream_unlock(&queue->lock);
    if (ready) {
        task->transfer = NULL;
        return true;
    }
    unsigned phase = TASK_RUNNING;
    if (__atomic_compare_exchange_n(&task->phase, &phase, TASK_WAITING, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&task->phase, __ATOMIC_ACQUIRE) != TASK_DONE)
            linux_call(202, (long)(uintptr_t)&task->phase, 128, TASK_WAITING, 0, 0, 0);
    }
    return false;
}

/* The task retains its result and can be awaited later, but it must no
 * longer borrow the lexical budget record when that scope ends. Waiting
 * here does not consume the task handle or silently serialize its spawn. */
static void finish_budget_tasks(State *s, WorkBudget *budget) {
    TaskScope *scope = s->tasks;
    if (!scope) return;
    for (Task *task = scope->first; task; task = task->next) {
        if (task_budget(task) != budget) continue;
        if (task_claim(task)) {
            task_call(s, task, scope->lane);
            task->entry = NULL;
            __atomic_store_n(&task->phase, TASK_DONE, __ATOMIC_RELEASE);
        }
        task->budgeted = false;
    }
}

static Task *task_take(TaskLane *lane) {
    Scheduler *pool = lane->pool;
    unsigned index = lane->id;
    for (unsigned i = 0; i < pool->workers; ++i) {
        TaskLane *queue = pool->lanes + index;
        stream_lock(&queue->lock);
        Task *task = i ? queue->front : queue->back;
        if (task) task_unlink(queue, task);
        stream_unlock(&queue->lock);
        if (task) return task;
        if (++index == pool->workers) index = 0;
    }
    return NULL;
}

static void task_remote(State *s, TaskLane *lane, Task *task) {
    if (task->transfer) {
        State *local = task->transfer;
        *local = (State){.root = heap_root(s), .limit = s->limit, .stack_limit = s->stack_limit,
                         .cpu = s->cpu, .machine = s->machine, .targets = s->targets, .facilities = s->facilities,
                         .spawn = s->spawn, .join = s->join};
#ifdef QS_NUMA
        local->pages.policy = task->policy;
#endif
        task_call(local, task, lane->id);
        if (local->parallel) local->stop_parallel(local);
    } else {
        task_call(s, task, lane->id);
#ifdef QS_TASK_WORD_PACKETS
        ReasonPayload *reasons = task_reason_texts(task);
        bool owned = reasons && (reason_payload_owns(reasons) || reason_payload_owns(reasons + 1));
#ifdef QS_TASK_OUTCOMES
        WorkerOutcome *failed = failed_outcome(task->outcome);
        owned |= failed && outcome_status_owned(failed->status);
#endif
        if (!task_words(task))
            for (unsigned i = 0; i < task_results(task); ++i) owned |= task_result_address(task)[i].owner != NULL;
#else
        bool owned = reason_payload_owns(&task->error.reason) || reason_payload_owns(&task->secondary.reason);
        for (unsigned i = 0; i < task->results; ++i)
            owned |= task->values[task->arguments + i].owner != NULL;
#endif
        if (owned) {
            task_discard(task);
#ifdef QS_TASK_WORD_PACKETS
            if (task_words(task)) *task_result_word(task) = 0;
            else for (unsigned i = 0; i < task_results(task); ++i) task_result_address(task)[i] = (Value){0};
#else
            for (unsigned i = 0; i < task->results; ++i) task->values[task->arguments + i] = (Value){0};
#endif
#ifdef QS_TASK_WORD_PACKETS
            if (reasons) reasons[0] = reasons[1] = (ReasonPayload){0};
            task->error = (TaskDiagnostic){ERROR, task->line, E_DENIED, false};
            task->secondary = (TaskDiagnostic){0};
#else
            task->error = (Diagnostic){ERROR, task->line, E_DENIED, false, (ReasonPayload){0}};
            task->secondary = (Diagnostic){0};
#endif
        }
        drain_heap(s);
    }
    uintptr_t address = (uintptr_t)&task->phase;
    if (__atomic_exchange_n(&task->phase, TASK_DONE, __ATOMIC_RELEASE) == TASK_WAITING)
        linux_call(202, (long)address, 129, 1, 0, 0, 0);
}

static int task_worker(State *s, Value *out, Value *input) {
    (void)out;
    TaskLane *lane = (TaskLane *)(uintptr_t)input->bits;
    Scheduler *pool = lane->pool;
    for (;;) {
        unsigned epoch = __atomic_load_n(&pool->epoch, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&pool->closing, __ATOMIC_ACQUIRE)) break;
        Task *task = task_take(lane);
        if (task) {
            task_remote(s, lane, task);
            continue;
        }
        __atomic_add_fetch(&pool->waiting, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&pool->epoch, __ATOMIC_SEQ_CST) == epoch)
            linux_call(202, (long)(uintptr_t)&pool->epoch, 128, epoch, 0, 0, 0);
        __atomic_sub_fetch(&pool->waiting, 1, __ATOMIC_SEQ_CST);
    }
    return OK;
}

static void task_stop(State *s, Scheduler *pool) {
    if (!pool->active) return;
    __atomic_store_n(&pool->closing, 1, __ATOMIC_RELEASE);
    task_signal(pool, INT32_MAX);
    for (unsigned i = 1; i <= pool->active; ++i) {
        Value *worker = &pool->lanes[i].worker;
        if (s->tag) cleanup_entry(s, s->join, worker);
        else s->join(s, NULL, worker);
    }
}

static int task_start(State *s, Scheduler *pool, unsigned stack) {
    if (!s->spawn || !s->join || !stack || stack > MAX_STACK) return failure(s, E_DENIED);
    uintptr_t raw = (uintptr_t)(pool + 1);
    pool->lanes = (TaskLane *)((raw + LANE_ALIGNMENT - 1) & ~(uintptr_t)(LANE_ALIGNMENT - 1));
    for (unsigned i = 0; i < pool->workers; ++i) pool->lanes[i] = (TaskLane){.pool = pool, .id = i};
    for (unsigned i = 1; i < pool->workers; ++i) {
        TaskLane *lane = pool->lanes + i;
        Value input = number((uintptr_t)lane);
        if (s->spawn(s, &lane->worker, &input, task_worker, ((uint64_t)stack << 32) | 1, NULL)) {
            task_stop(s, pool);
            return (int)s->tag;
        }
        ++pool->active;
    }
    return OK;
}
#endif

#ifdef QS_TASK_OUTCOMES
static int close_scheduler(State *s, uint64_t *handle, Delivery *to) {
    Scheduler *pool = (Scheduler *)(uintptr_t)*handle;
    *handle = 0;
    deliver_tasks(s, &pool->scope, to);
#else
static int task_finish_scheduler(State *s, Value *out, Value *handle) {
    (void)out;
    Scheduler *pool = (Scheduler *)(uintptr_t)handle->bits;
    task_drain(s, &pool->scope);
#endif
#ifdef QS_THREADS
    task_stop(s, pool);
    s->finish_budget_tasks = pool->outer_budget_tasks;
#endif
    s->tasks = pool->outer;
#ifdef QS_TASK_OUTCOMES
    reclaim(pool->storage);
#else
    release((Value){.owner = pool->storage});
    *handle = (Value){0};
#endif
    return (int)s->tag;
}

#ifdef QS_TASK_OUTCOMES
static int task_finish_scheduler(State *s, Value *out, Value *handle) {
    (void)out;
    return close_scheduler(s, &handle->bits, &(Delivery){.kept = &handle->bits});
}
#endif

int rt_scheduler_open(State *s, Value *handle, Value *count, Value *node, unsigned stack) {
    if (!count->bits || count->bits > THREAD_CORES || s->region || s->authority || s->request)
        return failure(s, E_DENIED);
    unsigned workers = (unsigned)count->bits;
    size_t bytes = sizeof(Scheduler);
#ifdef QS_THREADS
    if (workers > 1) bytes += LANE_ALIGNMENT - 1 + workers * sizeof(TaskLane);
#else
    (void)stack;
    if (workers > 1) return failure(s, E_DENIED);
#endif
    Allocation *storage = acquire(s, bytes);
    if (!storage) return failure(s, E_MEMORY);
    Scheduler *pool = (Scheduler *)(void *)storage->data;
    *pool = (Scheduler){.storage = storage, .scope = {.pool = pool}, .outer = s->tasks, .workers = workers};
#ifdef QS_THREADS
    if (workers > 1 && task_start(s, pool, stack)) {
        release((Value){.owner = storage});
        return (int)s->tag;
    }
#endif
    s->tasks = &pool->scope;
#ifdef QS_THREADS
    pool->outer_budget_tasks = s->finish_budget_tasks;
    s->finish_budget_tasks = finish_budget_tasks;
#endif
    *handle = number((uintptr_t)pool);
    rt_track(s, node, handle, task_finish_scheduler);
    return OK;
}

#ifdef QS_TASK_OUTCOMES
int rt_scheduler_close(State *s, Value *handle, Value *node) {
    rt_consume(s, node);
    return close_scheduler(s, &handle->bits, &(Delivery){0});
}

uint64_t rt_scheduler_close_outcome(State *s, uint64_t *handle, Value *node, unsigned bytes, unsigned char *payload) {
    rt_consume(s, node);
    Delivery to = {.payload = payload, .bytes = bytes};
    close_scheduler(s, handle, &to);
    return typed_failure(to.status) ? to.status : s->tag;
}
#else
int rt_scheduler_close(State *s, Value *handle, Value *node) {
    rt_consume(s, node);
    return task_finish_scheduler(s, NULL, handle);
}
#endif

#ifdef QS_TASK_OUTCOMES
static int spawn_task(State *s, void *handle, const void *input, Entry entry, unsigned layout, const WorkerPlan *plan,
                      bool words, bool raw_handle) {
#elif defined(QS_TASK_WORD_PACKETS)
static inline __attribute__((always_inline)) int spawn_task(State *s, void *handle, const void *input,
                                                            Entry entry, unsigned layout, bool words, bool raw_handle) {
#endif
#ifdef QS_TASK_WORD_PACKETS
    TaskScope *group = s->tasks;
    unsigned count = task_argument_count(layout);
#if defined(QS_TASK_NO_HEADERS) || defined(QS_TASK_CODES_ONLY)
    unsigned results = task_result_count(layout, false);
#else
    unsigned results = task_result_count(layout, words);
#endif
    const Value *args = input;
#else
int rt_task_spawn(State *s, Value *handle, Value *args, Entry entry, unsigned layout) {
    TaskScope *group = s->tasks;
    unsigned count = layout & UINT16_MAX;
    unsigned results = (layout & ~TASK_STATE) >> 16;
#endif
    if (!group || s->region || s->authority || s->request || !entry ||
#ifdef QS_TASK_WORD_PACKETS
        count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value) || (words && results != 1))
#else
        count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value))
#endif
        return failure(s, E_DENIED);
    bool frame_bounded = false;
    for (Frame *frame = s->frame; frame && !frame_bounded; frame = frame->parent)
        frame_bounded = frame->limits != NULL;
    bool bounded = frame_bounded || s->budget;
#ifdef QS_TASK_WORD_PACKETS
#ifdef QS_TASK_CODES_ONLY
    if (layout & TASK_LAYOUT_REASON_VALUES) return failure(s, E_DENIED);
    const TaskReasonLayout reasons = TASK_REASON_CODES;
#elif defined(QS_TASK_HEADERS_ONLY)
    if (layout & TASK_LAYOUT_REASON_VALUES) return failure(s, E_DENIED);
    const TaskReasonLayout reasons = layout & TASK_LAYOUT_REASON_HEADERS ? TASK_REASON_HEADERS : TASK_REASON_CODES;
#elif defined(QS_TASK_NO_HEADERS)
    const TaskReasonLayout reasons = !words || (layout & TASK_LAYOUT_REASON_VALUES) ? TASK_REASON_VALUES : TASK_REASON_CODES;
#else
    bool headers = words && (layout & TASK_LAYOUT_REASON_HEADERS);
    bool values = !words || (layout & TASK_LAYOUT_REASON_VALUES);
#ifdef QS_TASK_OUTCOMES
    if (plan && !values && !headers) return failure(s, E_DENIED);
#endif
    if (headers && values) return failure(s, E_DENIED);
    TaskReasonLayout reasons = values ? TASK_REASON_VALUES : headers ? TASK_REASON_HEADERS : TASK_REASON_CODES;
#endif
    size_t payload = task_payload_bytes(count, results, words);
    size_t reason_bytes = task_reason_bytes(reasons);
    size_t bytes = sizeof(Task) + payload + reason_bytes;
#else
    size_t bytes = sizeof(Task) + (count + results) * sizeof(Value);
#endif
#ifdef QS_THREADS
    bool threaded = !frame_bounded && group->pool->workers > 1;
    bool transfer = threaded && (layout & TASK_STATE);
    if (transfer) bytes += sizeof(State);
    if (s->budget) bytes += sizeof(WorkBudget *);
#ifdef QS_TASK_WORD_PACKETS
    if (threaded && !words) {
        for (unsigned i = 0; i < count; ++i)
#else
    if (threaded) {
        for (unsigned i = 0; i < count; ++i)
#endif
            if (!publish_value(args[i])) return failure(s, E_DENIED);
    }
#endif
#ifdef QS_TASK_OUTCOMES
    size_t before = bytes;
    if (plan) bytes += sizeof(WorkerOutcome) + plan->bytes;
#endif
    Allocation *storage = acquire(s, bytes);
    if (!storage) return failure(s, E_MEMORY);
    Task *task = (Task *)(void *)storage->data;
    *task = (Task){.storage = storage, .scope = group, .entry = entry, .previous = group->last,
#ifdef QS_TASK_WORD_PACKETS
#ifdef QS_TASK_CODES_ONLY
                   .line = s->line, .arguments = (unsigned)task_payload_bytes(count, 0, true)};
#elif defined(QS_TASK_WORD_ONLY)
                   .line = s->line, .arguments = task_argument_layout(count, true, reasons) & ~TASK_WORDS};
#else
                   .line = s->line, .arguments = task_argument_layout(count, words, reasons), .results = results};
#endif
#else
                   .line = s->line, .arguments = count, .results = results};
#endif
#ifdef QS_NUMA
    task->policy = current_cache(s)->policy;
#endif
#ifdef QS_TASK_WORD_PACKETS
    if (words) {
        uint64_t *packet = (uint64_t *)(void *)task->values;
        const uint64_t *scalars = input;
        for (unsigned i = 0; i < count; ++i) packet[i] = scalars[i];
        packet[count] = 0;
    } else {
        for (unsigned i = 0; i < count; ++i) task->values[i] = retain(args[i]);
        for (unsigned i = 0; i < results; ++i) task_result_address(task)[i] = (Value){0};
    }
    if (reasons == TASK_REASON_VALUES) {
        ReasonPayload *diagnostics = task_reason_texts(task);
        diagnostics[0] = diagnostics[1] = (ReasonPayload){0};
    } else if (reasons == TASK_REASON_HEADERS) {
        const unsigned char **diagnostics = task_reason_headers(task);
        diagnostics[0] = diagnostics[1] = NULL;
    }
#ifdef QS_TASK_OUTCOMES
    if (plan) {
        task->outcome = (WorkerOutcome *)(void *)(storage->data + before);
        task->outcome->plan = plan;
        task->outcome->storage = storage;
        task->outcome->status = OUTCOME_OK_TAG;
    }
#endif
#else
    for (unsigned i = 0; i < count; ++i) task->values[i] = retain(args[i]);
    for (unsigned i = 0; i < results; ++i) task->values[count + i] = (Value){0};
#endif
    if (group->last) group->last->next = task;
    else group->first = task;
    group->last = task;
#ifdef QS_TASK_WORD_PACKETS
    if (raw_handle) *(uint64_t *)handle = (uintptr_t)task;
    else *(Value *)handle = number((uintptr_t)task);
#else
    *handle = number((uintptr_t)task);
#endif
#ifdef QS_THREADS
    if (s->budget) {
        task->budgeted = true;
        *task_budget_slot(task) = s->budget;
    }
    if (bounded && !threaded) {
#else
    if (bounded) {
#endif
        task_call(s, task, group->lane);
        task->entry = NULL;
    }
#ifdef QS_THREADS
#ifdef QS_TASK_WORD_PACKETS
    if (transfer) task->transfer = (State *)(void *)((unsigned char *)task->values + payload + reason_bytes +
                                                    (task->budgeted ? sizeof(WorkBudget *) : 0));
#else
    if (transfer) task->transfer = (State *)(void *)((unsigned char *)(task->values + count + results) +
                                                    (task->budgeted ? sizeof(WorkBudget *) : 0));
#endif
    if (threaded) task_queue(task);
#endif
    return OK;
}

#ifdef QS_TASK_OUTCOMES
int rt_task_spawn_outcomes(State *s, Value *handle, Value *args, Entry entry, unsigned layout, const WorkerPlan *plan) {
    return spawn_task(s, handle, args, entry, layout, plan, false, false);
}

int rt_task_spawn_outcomes_word(State *s, Value *handle, const uint64_t *args, Entry entry, unsigned layout,
                                const WorkerPlan *plan) {
    return spawn_task(s, handle, args, entry, layout, plan, true, false);
}

int rt_task_spawn_outcomes_word_raw(State *s, uint64_t *handle, const uint64_t *args, Entry entry, unsigned layout,
                                    const WorkerPlan *plan) {
    return spawn_task(s, handle, args, entry, layout, plan, true, true);
}
#endif

#ifdef QS_TASK_WORD_PACKETS
#ifndef QS_TASK_OUTCOMES
#ifndef QS_TASK_WORD_ONLY
int rt_task_spawn(State *s, Value *handle, Value *args, Entry entry, unsigned layout) {
    return spawn_task(s, handle, args, entry, layout, false, false);
}
#endif

int rt_task_spawn_word(State *s, Value *handle, const uint64_t *args, Entry entry, unsigned layout) {
    return spawn_task(s, handle, args, entry, layout, true, false);
}

int rt_task_spawn_word_raw(State *s, uint64_t *handle, const uint64_t *args, Entry entry, unsigned layout) {
    return spawn_task(s, handle, args, entry, layout, true, true);
}
#endif

static int task_result(State *s, Task *task, void *out, bool word_out) {
#ifdef QS_TASK_WORD_ONLY
    (void)word_out;
#endif
#else
static int task_result(State *s, Task *task, Value *out) {
#endif
#ifdef QS_THREADS
    if (task->transfer && !adopt_heap(s, task->transfer)) {
        task_discard(task);
        adopt_heap(s, task->transfer);
        return failure(s, E_MEMORY);
    }
#endif
    if (task->error.tag) {
#ifdef QS_TASK_WORD_PACKETS
        if (!task_words(task))
            for (unsigned i = 0; i < task_results(task); ++i) release(task_result_address(task)[i]);
#else
        for (unsigned i = 0; i < task->results; ++i) release(task->values[task->arguments + i]);
#endif
        s->tag = task->error.tag;
        s->problem = task->error.problem;
        s->line = task->error.line;
#ifdef QS_TASK_WORD_PACKETS
        ReasonPayload *reasons = task_reason_texts(task);
        const unsigned char **headers = task_reason_headers(task);
        replace_reason_payload(&s->reason, reasons ? reasons[0] : headers ? reason_header_payload(headers[0], false) : (ReasonPayload){0});
        release_reason_payload(&s->secondary.reason);
        s->secondary = (Diagnostic){task->secondary.tag, task->secondary.line, task->secondary.problem,
                                    task->secondary.more, reasons ? reasons[1] :
                                                        headers ? reason_header_payload(headers[1], false) : (ReasonPayload){0}};
#else
        replace_reason_payload(&s->reason, task->error.reason);
        release_reason_payload(&s->secondary.reason);
        s->secondary = task->secondary;
#endif
        return (int)s->tag;
    }
    if (out) {
#ifdef QS_TASK_WORD_ONLY
        *(uint64_t *)out = *task_result_word(task);
#elif defined(QS_TASK_WORD_PACKETS)
        if (task_words(task)) {
            uint64_t bits = *task_result_word(task);
            if (word_out) *(uint64_t *)out = bits;
            else replace(out, number(bits));
        } else {
            Value *dest = out;
            for (unsigned i = 0; i < task_results(task); ++i) replace(dest + i, task_result_address(task)[i]);
        }
#else
        for (unsigned i = 0; i < task->results; ++i) replace(out + i, task->values[task->arguments + i]);
#endif
    } else task_discard(task);
    return OK;
}

#ifdef QS_TASK_OUTCOMES
static int finish_task(State *s, void *out, Task *task, bool word_out) {
    TaskScope *group = s->tasks;
#elif defined(QS_TASK_WORD_PACKETS)
static int task_await_object(State *s, void *out, Task *task, bool word_out) {
    TaskScope *group = s->tasks;
#else
int rt_task_await(State *s, Value *out, Value *handle) {
    Task *task = (Task *)(uintptr_t)handle->bits;
    TaskScope *group = s->tasks;
    if (!group || !task || task->scope != group) return failure(s, E_DENIED);
#endif
#ifdef QS_THREADS
    if (task_claim(task)) task_call(s, task, group->lane);
#else
    if (task->entry) task_call(s, task, group->lane);
#endif
    if (task->previous) task->previous->next = task->next;
    else group->first = task->next;
    if (task->next) task->next->previous = task->previous;
    else group->last = task->previous;
#ifdef QS_TASK_WORD_PACKETS
    if (!task_words(task))
        for (Value *value = task->values, *past = task_result_address(task); value < past; ++value) release(*value);
    int status = task_result(s, task, out, word_out);
#else
    for (unsigned i = 0; i < task->arguments; ++i) release(task->values[i]);
    int status = task_result(s, task, out);
#endif
#ifndef QS_TASK_OUTCOMES
    release((Value){.owner = task->storage});
#endif
#ifndef QS_TASK_WORD_PACKETS
    *handle = (Value){0};
#endif
    return status;
}

#ifdef QS_TASK_OUTCOMES
static int take_task(State *s, Value *out, Value *handle) {
    Task *task = (Task *)(uintptr_t)handle->bits;
    finish_task(s, out, task, false);
    return arrive(s, &handle->bits, task->storage, task->outcome);
}

static int task_await_object(State *s, void *out, Task *task, bool word_out) {
    int status = finish_task(s, out, task, word_out);
    WorkerOutcome *failed = failed_outcome(task->outcome);
    if (failed) s->reason = discard_outcome(failed);
    reclaim(task->storage);
    return status;
}

static uint64_t await_outcome(State *s, void *out, Task *task, bool word_out, unsigned bytes, unsigned char *payload) {
    uint64_t status = (unsigned)finish_task(s, out, task, word_out);
    WorkerOutcome *failed = failed_outcome(task->outcome);
    if (failed) {
        move_bytes(payload, failed->payload, bytes);
        status = failed->status;
    }
    reclaim(task->storage);
    return status;
}
#endif

#ifdef QS_TASK_WORD_PACKETS
static inline bool task_admitted(State *s, const Task *task, bool word_out) {
    return s->tasks && task && task->scope == s->tasks && (!word_out || task_words(task));
}

static int task_await_value(State *s, void *out, Value *handle, bool word_out) {
    Task *task = (Task *)(uintptr_t)handle->bits;
    if (!task_admitted(s, task, word_out)) return failure(s, E_DENIED);
    int status = task_await_object(s, out, task, word_out);
    *handle = (Value){0};
    return status;
}

int rt_task_await(State *s, Value *out, Value *handle) {
#ifdef QS_TASK_WORD_ONLY
    (void)out;
    return task_await_value(s, NULL, handle, true);
#else
    return task_await_value(s, out, handle, false);
#endif
}

TaskWord rt_task_await_word(State *s, Value *handle) {
    TaskWord result = {0};
    result.status = (unsigned)task_await_value(s, &result.bits, handle, true);
    return result;
}

TaskWord rt_task_await_word_raw(State *s, uint64_t *handle) {
    TaskWord result = {0};
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, true)) {
        result.status = (unsigned)failure(s, E_DENIED);
        return result;
    }
    result.status = (unsigned)task_await_object(s, &result.bits, task, true);
    *handle = 0;
    return result;
}

#ifdef QS_TASK_OUTCOMES
uint64_t rt_task_await_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, false)) return (unsigned)failure(s, E_DENIED);
    *handle = 0;
    return await_outcome(s, out, task, false, bytes, payload);
}

OutcomeWord rt_task_await_outcome_word(State *s, uint64_t *handle, unsigned bytes, unsigned char *payload) {
    Task *task = (Task *)(uintptr_t)*handle;
    OutcomeWord result = {0};
    if (!task_admitted(s, task, true)) {
        result.status = (unsigned)failure(s, E_DENIED);
        return result;
    }
    *handle = 0;
    result.status = await_outcome(s, &result.bits, task, true, bytes, payload);
    return result;
}
#endif
#endif
