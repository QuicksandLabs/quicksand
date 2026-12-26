#include "pages.h"
#include "native_machine.h"
#include "task_layout.h"
#include "task_reason.h"
#ifdef QS_TASK_NATIVE_OUTCOMES
#include "native_task_outcome.h"
#define TASK_TARGET_PARAM , const NativeDiagnosticTarget *target
#define TASK_TARGET_ARG , target
#define TASK_DEFAULT_TARGET , NULL
#else
#define TASK_TARGET_PARAM
#define TASK_TARGET_ARG
#define TASK_DEFAULT_TARGET
#endif

typedef struct Task Task;
typedef struct Scheduler Scheduler;
typedef struct TaskLane TaskLane;

typedef struct TaskScope {
    Scheduler *pool;
    Task *first, *last;
    unsigned lane;
#ifdef QS_TASK_NATIVE_OUTCOMES
    unsigned char *diagnostics;
    size_t diagnostic_stride;
#endif
} TaskScope;

struct Scheduler {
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

#if defined(QS_TASK_WORD_ONLY)
#ifdef QS_TASK_NATIVE_OUTCOMES
typedef union { WordEntry word; uintptr_t address; } TaskEntry;
#else
typedef WordEntry TaskEntry;
#endif
#elif defined(QS_TASK_WORD_PACKETS)
typedef union {
    Entry value;
    WordEntry word;
#ifdef QS_TASK_NATIVE_OUTCOMES
    uintptr_t address;
#endif
} TaskEntry;
#else
typedef Entry TaskEntry;
#endif

struct Task {
    Task *previous, *next;
    TaskScope *scope;
    TaskEntry entry;
#ifdef QS_TASK_NATIVE_OUTCOMES
    const NativeDiagnosticPlan *outcome;
#endif
#ifdef QS_TASK_TYPED_DROPS
    TaskResultTransfer result_transfer;
#endif
    TaskDiagnostic error, secondary;
    unsigned line, arguments;
#if !defined(QS_TASK_WORD_ONLY) || defined(QS_TASK_MULTI_WORDS)
    unsigned results;
#endif
#ifdef QS_NUMA
    unsigned policy;
#endif
#ifdef QS_THREADS
    Task *left, *right;
    TaskLane *queue;
    State *transfer;
    struct TaskBounds *bounds;
    LimitShare *share;
    ShareLink link;
    unsigned phase, budgeted;
#endif
};

#ifdef QS_THREADS
enum { TASK_LIMITS = 8 };

typedef struct TaskBounds {
    size_t room;
    unsigned count;
    struct {
        const Limits *limits;
        uint32_t depth_left;
    } frames[TASK_LIMITS];
} TaskBounds;
#endif

_Static_assert(sizeof(Task) % _Alignof(uint64_t) == 0, "native task packet alignment");

static inline unsigned char *task_payload(Task *task) {
    return (unsigned char *)(void *)(task + 1);
}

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
#if defined(QS_TASK_WORD_ONLY) && !defined(QS_TASK_MULTI_WORDS)
    (void)task;
    return 1;
#else
    return task->results;
#endif
}

static inline unsigned char *task_result_address(Task *task) {
#ifdef QS_TASK_CODES_ONLY
    return task_payload(task) + task->arguments;
#elif defined(QS_TASK_HEADERS_ONLY)
    return task_payload(task) + (task->arguments & ~TASK_ARGUMENT_REASON_HEADERS);
#elif defined(QS_TASK_NO_HEADERS)
    return task_payload(task) + (task->arguments & ~(TASK_WORDS | TASK_ARGUMENT_REASON_VALUES));
#else
    return task_payload(task) + task_argument_bytes(task->arguments);
#endif
}

static inline Value *task_result_values(Task *task) {
    return (Value *)(void *)task_result_address(task);
}

static inline uint64_t *task_result_word(Task *task) {
    return (uint64_t *)(void *)task_result_address(task);
}

static inline unsigned char *task_reason_payload(Task *task) {
    return task_result_address(task) + task_payload_bytes(0, task_results(task), task_words(task));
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

#ifdef QS_TASK_NATIVE_OUTCOMES
static inline unsigned char *task_native_payload(Task *task) {
    unsigned char *payload = task_reason_payload(task);
    if (task_reason_texts(task)) payload += task_reason_bytes(TASK_REASON_VALUES);
    else if (task_reason_headers(task)) payload += task_reason_bytes(TASK_REASON_HEADERS);
    return payload;
}


static void task_call_native(State *s, Task *task) {
    call_native_task_outcome(s, task->outcome, task->entry.address, (const uint64_t *)(const void *)task_payload(task),
                             task_result_word(task), task_native_payload(task));
}
#endif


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
#ifdef QS_TASK_NATIVE_OUTCOMES
        if (capture_native_reason_header(s->problem, s->reason, headers) &&
            capture_native_reason_header(s->secondary.problem, s->secondary.reason, headers + 1)) return;
#else
        if (capture_reason_header(s->problem, s->reason, headers) &&
            capture_reason_header(s->secondary.problem, s->secondary.reason, headers + 1)) return;
#endif
        headers[0] = headers[1] = NULL;
    } else if (!custom_reason(s->problem) && !custom_reason(s->secondary.problem) &&
               !reason_payload_owns(&s->reason) && !reason_payload_owns(&s->secondary.reason)) return;
    release_reason_payload(&s->reason);
    release_reason_payload(&s->secondary.reason);
    task->error = (TaskDiagnostic){ERROR, s->line, E_DENIED, false};
    task->secondary = (TaskDiagnostic){0};
}
#endif

static inline Value *task_values(Task *task) {
    return (Value *)(void *)task_payload(task);
}

static bool task_entry_present(const Task *task) {
#ifdef QS_TASK_NATIVE_OUTCOMES
    if (task->outcome) return task->entry.address != 0;
#endif
#if defined(QS_TASK_WORD_PACKETS) && !defined(QS_TASK_WORD_ONLY)
    return task_words(task) ? task->entry.word != NULL : task->entry.value != NULL;
#else
#ifdef QS_TASK_NATIVE_OUTCOMES
    return task->entry.word != NULL;
#else
    return task->entry != NULL;
#endif
#endif
}

static void task_clear_entry(Task *task) {
#ifdef QS_TASK_NATIVE_OUTCOMES
    if (task->outcome) { task->entry.address = 0; return; }
#endif
#if defined(QS_TASK_WORD_PACKETS) && !defined(QS_TASK_WORD_ONLY)
    if (task_words(task)) task->entry.word = NULL;
    else task->entry.value = NULL;
#else
#ifdef QS_TASK_NATIVE_OUTCOMES
    task->entry.word = NULL;
#else
    task->entry = NULL;
#endif
#endif
}

#ifdef QS_THREADS
_Static_assert(sizeof(Task) == offsetof(Task, phase) + sizeof(uint64_t),
               "budget flag occupies the task header padding");

static WorkBudget **task_budget_slot(Task *task) {
#ifdef QS_TASK_WORD_PACKETS
    unsigned char *after = task_reason_payload(task);
    if (task_reason_texts(task)) after += task_reason_bytes(TASK_REASON_VALUES);
    else if (task_reason_headers(task)) after += task_reason_bytes(TASK_REASON_HEADERS);
#ifdef QS_TASK_NATIVE_OUTCOMES
    after += task_native_bytes(task->outcome);
#endif
    return (WorkBudget **)(void *)after;
#else
    return (WorkBudget **)(void *)(task_values(task) + task->arguments + task->results);
#endif
}

static WorkBudget *task_budget(Task *task) {
    return task->budgeted ? *task_budget_slot(task) : NULL;
}
#endif

static int task_await_object(State *s, void *out, Task *task TASK_TARGET_PARAM);

static void task_drain(State *s, TaskScope *scope) {
    while (scope->first) {
        Task *task = scope->first;
#ifdef QS_TASK_NATIVE_OUTCOMES
        NativeDiagnosticTarget destination = native_diagnostic_target(scope->diagnostics, scope->diagnostic_stride,
                                                                       s->reason, s->secondary.reason);
#define TASK_DRAIN_TARGET , &destination
#else
#define TASK_DRAIN_TARGET
#endif
        if (s->tag) {
            CleanupState saved;
            begin_cleanup(s, &saved);
            int status = task_await_object(s, NULL, task TASK_DRAIN_TARGET);
            end_cleanup(s, &saved, status);
        } else task_await_object(s, NULL, task TASK_DRAIN_TARGET);
    }
#undef TASK_DRAIN_TARGET
}

#ifdef QS_THREADS
static void finish_budget_tasks(State *s, WorkBudget *budget);
#endif

static void task_call(State *s, Task *task, unsigned lane) {
    TaskScope *outer = s->tasks;
    TaskScope scope = {.pool = task->scope->pool, .lane = lane};
#ifdef QS_TASK_NATIVE_OUTCOMES
    if (task->outcome) {
        scope.diagnostics = task_native_payload(task) + task_primary_bytes(task->outcome) +
                            diagnostic_stride(task->outcome->secondary_bytes);
        scope.diagnostic_stride = diagnostic_stride(task->outcome->scope_bytes);
    }
#endif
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
#ifdef QS_THREADS
    Frame *outer_frame = s->frame, bounded[TASK_LIMITS];
    if (task->bounds) {
        TaskBounds *bounds = task->bounds;
        size_t ceiling = s->stack + bounds->room;
        for (unsigned i = 0; i < bounds->count; ++i) {
            bounded[i] = (Frame){s->frame, bounds->frames[i].limits, ceiling, *heap_limit(s), NULL,
                                 (uint32_t)s->stack, bounds->frames[i].depth_left};
            s->frame = bounded + i;
        }
    }
#endif
    if (!s->tag && !rt_stack_probe(s, TASK_RESERVE)) {
        s->stack += TASK_RESERVE;
#ifdef QS_TASK_NATIVE_OUTCOMES
        if (task->outcome) task_call_native(s, task);
        else
#endif
#if defined(QS_TASK_WORD_ONLY)
#ifdef QS_TASK_NATIVE_OUTCOMES
        task->entry.word(s, task_result_word(task), (const uint64_t *)(const void *)task_payload(task));
#else
        task->entry(s, task_result_word(task), (const uint64_t *)(const void *)task_payload(task));
#endif
#elif defined(QS_TASK_WORD_PACKETS)
        if (task_words(task))
            task->entry.word(s, task_result_word(task), (const uint64_t *)(const void *)task_payload(task));
        else task->entry.value(s, task_result_values(task), task_values(task));
#else
        task->entry(s, task_values(task) + task->arguments, task_values(task));
#endif
        task_drain(s, &scope);
        s->stack -= TASK_RESERVE;
    }
#ifdef QS_THREADS
    s->frame = outer_frame;
#endif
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

#ifdef QS_TASK_UNIQUE_TEXT
static void task_drop_unique_result(Task *task) {
    uint64_t *word = task_result_word(task);
    release_unique_whole_text((unsigned char *)(uintptr_t)*word);
    *word = 0;
}
#endif

static void task_discard(Task *task) {
#ifdef QS_TASK_WORD_PACKETS
#ifdef QS_TASK_UNIQUE_TEXT
    task_drop_unique_result(task);
#elif defined(QS_TASK_TYPED_DROPS)
    if (task->result_transfer) task->result_transfer(NULL, task_result_word(task));
    else if (!task_words(task))
        for (unsigned i = 0; i < task_results(task); ++i) release(task_result_values(task)[i]);
#else
    if (!task_words(task))
        for (unsigned i = 0; i < task_results(task); ++i) release(task_result_values(task)[i]);
#endif
    ReasonPayload *reasons = task_reason_texts(task);
    if (reasons) {
        release_reason_payload(reasons);
        release_reason_payload(reasons + 1);
    }
#else
    for (unsigned i = 0; i < task->results; ++i) release(task_values(task)[task->arguments + i]);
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
    uint64_t worker;
};

_Static_assert(sizeof(TaskLane) == LANE_ALIGNMENT, "task lane size");
_Static_assert(_Alignof(State) <= _Alignof(uint64_t), "task transfer alignment");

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
    if (!queue) return task_entry_present(task);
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
static void task_share_finish(State *s, ShareLink *link) {
    Task *task = (Task *)(void *)((unsigned char *)link - offsetof(Task, link));
    if (task_claim(task)) {
        task_call(s, task, task->scope->lane);
        task_clear_entry(task);
        __atomic_store_n(&task->phase, TASK_DONE, __ATOMIC_RELEASE);
    }
    if (task->transfer && share_adopt(s, task->transfer)) task->transfer = NULL;
    share_unlink(task->share, link);
    task->share = NULL;
}

static bool task_shared(const Task *task, const State *s) {
    for (LimitShare *share = s->share; share; share = share->outer)
        if (share == task->share) return true;
    return false;
}

static void finish_budget_tasks(State *s, WorkBudget *budget) {
    TaskScope *scope = s->tasks;
    if (!scope) return;
    for (Task *task = scope->first; task; task = task->next) {
        if (task_budget(task) != budget) continue;
        if (task_claim(task)) {
            task_call(s, task, scope->lane);
            task_clear_entry(task);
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
        *local = (State){.root = heap_root(s), .limit = task->share ? 0 : s->limit, .stack_limit = s->stack_limit,
                         .cpu = s->cpu, .machine = s->machine, .targets = s->targets, .facilities = s->facilities,
                         .spawn = s->spawn, .join = s->join, .share = task->share};
#ifdef QS_NUMA
        local->pages.policy = task->policy;
#endif
        task_call(local, task, lane->id);
        if (local->parallel) local->stop_parallel(local);
        if (local->share) {
            drain_heap(local);
            share_return(local);
            local->share = NULL;
        }
    } else {
        task_call(s, task, lane->id);
#ifdef QS_TASK_WORD_PACKETS
        ReasonPayload *reasons = task_reason_texts(task);
        bool owned = reasons && (reason_payload_owns(reasons) || reason_payload_owns(reasons + 1));
        if (!task_words(task))
            for (unsigned i = 0; i < task_results(task); ++i) owned |= task_result_values(task)[i].owner != NULL;
#else
        bool owned = reason_payload_owns(&task->error.reason) || reason_payload_owns(&task->secondary.reason);
        for (unsigned i = 0; i < task->results; ++i)
            owned |= task_values(task)[task->arguments + i].owner != NULL;
#endif
        if (owned) {
            task_discard(task);
#ifdef QS_TASK_WORD_PACKETS
            if (task_words(task))
                for (unsigned i = 0; i < task_results(task); ++i) task_result_word(task)[i] = 0;
            else for (unsigned i = 0; i < task_results(task); ++i) task_result_values(task)[i] = (Value){0};
#else
            for (unsigned i = 0; i < task->results; ++i) task_values(task)[task->arguments + i] = (Value){0};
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

static int task_worker(State *s, uint64_t *out, const uint64_t *input) {
    (void)out;
    TaskLane *lane = (TaskLane *)(uintptr_t)*input;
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
        uint64_t *worker = &pool->lanes[i].worker;
        if (s->tag) {
            CleanupState saved;
            begin_cleanup(s, &saved);
            int status = s->join(s, NULL, worker);
            end_cleanup(s, &saved, status);
        } else s->join(s, NULL, worker);
    }
}

static int task_start(State *s, Scheduler *pool, unsigned stack) {
    if (!s->spawn || !s->join || !stack || stack > MAX_STACK) return failure(s, E_DENIED);
    uintptr_t raw = (uintptr_t)(pool + 1);
    pool->lanes = (TaskLane *)((raw + LANE_ALIGNMENT - 1) & ~(uintptr_t)(LANE_ALIGNMENT - 1));
    for (unsigned i = 0; i < pool->workers; ++i) pool->lanes[i] = (TaskLane){.pool = pool, .id = i};
    for (unsigned i = 1; i < pool->workers; ++i) {
        TaskLane *lane = pool->lanes + i;
        uint64_t input = (uintptr_t)lane;
        if (s->spawn(s, &lane->worker, &input, (ThreadEntry){.word = task_worker},
                     ((uint64_t)stack << 32) | TASK_WORDS | 1, NULL)) {
            task_stop(s, pool);
            return (int)s->tag;
        }
        ++pool->active;
    }
    return OK;
}
#endif

static int finish_scheduler(State *s, Scheduler *pool) {
    task_drain(s, &pool->scope);
#ifdef QS_THREADS
    task_stop(s, pool);
    s->finish_budget_tasks = pool->outer_budget_tasks;
#endif
    s->tasks = pool->outer;
    reclaim_local(allocation_of_payload(pool));
    return (int)s->tag;
}

static int task_finish_scheduler(State *s, void *out, void *opaque) {
    (void)out;
    return finish_scheduler(s, (Scheduler *)(void *)opaque);
}

int rt_scheduler_open(State *s, Duty *node, uint64_t count, unsigned stack
#ifdef QS_TASK_NATIVE_OUTCOMES
                      , unsigned char *diagnostics, unsigned diagnostic_stride
#endif
                      ) {
    if (!count || count > THREAD_CORES || s->region || s->authority || s->request)
        return failure(s, E_DENIED);
    unsigned workers = (unsigned)count;
    size_t bytes = sizeof(Scheduler);
#ifdef QS_THREADS
    if (workers > 1) bytes += LANE_ALIGNMENT - 1 + workers * sizeof(TaskLane);
#else
    (void)stack;
    if (workers > 1) return failure(s, E_DENIED);
#endif
    Allocation *storage = acquire_unique(s, bytes);
    if (!storage) return failure(s, E_MEMORY);
    Scheduler *pool = (Scheduler *)(void *)storage->data;
    *pool = (Scheduler){.scope = {.pool = pool}, .outer = s->tasks, .workers = workers};
#ifdef QS_TASK_NATIVE_OUTCOMES
    pool->scope.diagnostics = diagnostics;
    pool->scope.diagnostic_stride = diagnostic_stride;
#endif
#ifdef QS_THREADS
    if (workers > 1 && task_start(s, pool, stack)) {
        reclaim_local(storage);
        return (int)s->tag;
    }
#endif
    s->tasks = &pool->scope;
#ifdef QS_THREADS
    pool->outer_budget_tasks = s->finish_budget_tasks;
    s->finish_budget_tasks = finish_budget_tasks;
#endif
    rt_track(s, node, pool, task_finish_scheduler);
    return OK;
}

int rt_scheduler_close(State *s, Duty *node) {
    Scheduler *pool = node->payload;
    rt_consume(s, node);
    return finish_scheduler(s, pool);
}

#ifdef QS_TASK_WORD_PACKETS
static inline __attribute__((always_inline)) int spawn_task(State *s, uint64_t *handle, const void *input,
                                                            TaskEntry entry, unsigned layout, bool words
#ifdef QS_TASK_TYPED_DROPS
                                                            , TaskResultTransfer result_transfer
#endif
#ifdef QS_TASK_NATIVE_OUTCOMES
                                                            , const NativeDiagnosticPlan *outcome
#endif
                                                            ) {
    TaskScope *group = s->tasks;
    unsigned count = task_argument_count(layout);
#if defined(QS_TASK_NO_HEADERS) || defined(QS_TASK_CODES_ONLY)
    unsigned results = task_result_count(layout, false);
#else
    unsigned results = task_result_count(layout, words);
#endif
    const Value *args = input;
#else
static inline __attribute__((always_inline)) int spawn_value_task(State *s, uint64_t *handle, Value *args,
                                                                   Entry entry, unsigned layout) {
    TaskScope *group = s->tasks;
    unsigned count = layout & UINT16_MAX;
    unsigned results = (layout & ~TASK_STATE) >> 16;
#endif
#if defined(QS_TASK_WORD_PACKETS) && !defined(QS_TASK_WORD_ONLY)
    bool present = words ? entry.word != NULL : entry.value != NULL;
#ifdef QS_TASK_NATIVE_OUTCOMES
    if (outcome) present = entry.address != 0;
#endif
#else
#ifdef QS_TASK_NATIVE_OUTCOMES
    bool present = outcome ? entry.address != 0 : entry.word != NULL;
#else
    bool present = entry != NULL;
#endif
#endif
    if (!group || s->region || s->authority || s->request || !present ||
#ifdef QS_TASK_WORD_PACKETS
        count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value) ||
#if defined(QS_TASK_WORD_ONLY) && !defined(QS_TASK_MULTI_WORDS)
        (words && results != 1))
#else
        (words && results > TASK_MAX_WORD_CELLS))
#endif
#else
        count > MAX_STACK / sizeof(Value) || results > MAX_STACK / sizeof(Value))
#endif
        return failure(s, E_DENIED);
#ifdef QS_TASK_NATIVE_OUTCOMES
    if (outcome && (!words || !(layout & TASK_STATE) || !(layout & TASK_LAYOUT_REASON_VALUES) ||
                    !native_task_plan_valid(outcome, results)))
        return failure(s, E_DENIED);
#endif
#ifdef QS_TASK_UNIQUE_TEXT
    if (!(layout & TASK_STATE)) return failure(s, E_DENIED);
#endif
#ifdef QS_TASK_TYPED_DROPS
    if (result_transfer && (!words || !(layout & TASK_STATE) || (results != 1
#ifdef QS_TASK_NATIVE_OUTCOMES
        && !(outcome && (outcome->success_type & LIST) && results == 2)
#endif
        ))) return failure(s, E_DENIED);
#endif
    bool frame_bounded = false;
#ifdef QS_THREADS
    TaskBounds limits = {0};
    Frame *heap_frame = NULL;
    bool spilled = false;
    for (Frame *frame = s->frame; frame; frame = frame->parent) {
        if (!frame->limits) continue;
        frame_bounded = true;
        if (frame->limits->heap != UINT32_MAX && !heap_frame) heap_frame = frame;
        bool seen = false;
        for (unsigned i = 0; i < limits.count; ++i) seen |= limits.frames[i].limits == frame->limits;
        if (seen) continue;
        if (limits.count == TASK_LIMITS) {
            spilled = true;
            continue;
        }
        limits.frames[limits.count].limits = frame->limits;
        limits.frames[limits.count++].depth_left = frame->depth_left;
    }
    if (frame_bounded) {
        size_t ceiling = s->frame->stack_limit;
        limits.room = ceiling > s->stack ? ceiling - s->stack : 0;
        for (unsigned i = 0, j = limits.count - 1; i < j; ++i, --j) {
            const Limits *outer_limits = limits.frames[i].limits;
            uint32_t outer_depth = limits.frames[i].depth_left;
            limits.frames[i] = limits.frames[j];
            limits.frames[j].limits = outer_limits;
            limits.frames[j].depth_left = outer_depth;
        }
    }
#else
    for (Frame *frame = s->frame; frame && !frame_bounded; frame = frame->parent)
        frame_bounded = frame->limits != NULL;
#endif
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
    if (headers && values) return failure(s, E_DENIED);
    TaskReasonLayout reasons = values ? TASK_REASON_VALUES : headers ? TASK_REASON_HEADERS : TASK_REASON_CODES;
#endif
    size_t payload = task_payload_bytes(count, results, words);
    size_t reason_bytes = task_reason_bytes(reasons);
    size_t bytes = sizeof(Task) + payload + reason_bytes;
#ifdef QS_TASK_NATIVE_OUTCOMES
    size_t native_bytes = task_native_bytes(outcome);
    bytes += native_bytes;
#endif
#else
    size_t bytes = sizeof(Task) + (count + results) * sizeof(Value);
#endif
#ifdef QS_THREADS
    bool threaded = !spilled && group->pool->workers > 1;
    LimitShare *share = NULL;
    if (threaded && (heap_frame || s->share)) {
        share = s->share ? s->share : share_open(s, heap_frame);
        threaded = share != NULL;
    }
    bool transfer = threaded && ((layout & TASK_STATE) || frame_bounded);
    if (transfer) bytes += sizeof(State);
    if (s->budget) bytes += sizeof(WorkBudget *);
    size_t bounds_at = (bytes + 7) & ~(size_t)7;
    if (threaded && frame_bounded) bytes = bounds_at + sizeof(TaskBounds);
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
    Allocation *storage = acquire_unique(s, bytes);
    if (!storage) return failure(s, E_MEMORY);
    Task *task = (Task *)(void *)storage->data;
#ifdef QS_THREADS
    TaskBounds *bounds = threaded && frame_bounded ? (TaskBounds *)(void *)((unsigned char *)task + bounds_at) : NULL;
#endif
    *task = (Task){.scope = group, .entry = entry, .previous = group->last,
#ifdef QS_TASK_WORD_PACKETS
#ifdef QS_TASK_CODES_ONLY
                   .line = s->line, .arguments = (unsigned)task_payload_bytes(count, 0, true)
#ifdef QS_TASK_MULTI_WORDS
                   , .results = results
#endif
                   };
#elif defined(QS_TASK_WORD_ONLY)
                   .line = s->line, .arguments = task_argument_layout(count, true, reasons) & ~TASK_WORDS
#ifdef QS_TASK_MULTI_WORDS
                   , .results = results
#endif
                   };
#else
                   .line = s->line, .arguments = task_argument_layout(count, words, reasons), .results = results};
#endif
#else
                   .line = s->line, .arguments = count, .results = results};
#endif
#ifdef QS_TASK_NATIVE_OUTCOMES
    task->outcome = outcome;
    if (native_bytes) __builtin_memset(task_native_payload(task), 0, native_bytes);
#endif
#ifdef QS_TASK_TYPED_DROPS
    task->result_transfer = result_transfer;
#endif
#ifdef QS_NUMA
    task->policy = current_cache(s)->policy;
#endif
#ifdef QS_THREADS
    if (bounds) {
        *bounds = limits;
        task->bounds = bounds;
    }
    if (share) {
        task->share = share;
        if (share->owner == s) share_link(share, &task->link, task_share_finish);
    }
#endif
#ifdef QS_TASK_WORD_PACKETS
    if (words) {
        uint64_t *packet = (uint64_t *)(void *)task_payload(task);
        const uint64_t *scalars = input;
        for (unsigned i = 0; i < count; ++i) packet[i] = scalars[i];
        for (unsigned i = 0; i < results; ++i) packet[count + i] = 0;
    } else {
        for (unsigned i = 0; i < count; ++i) task_values(task)[i] = retain(args[i]);
        for (unsigned i = 0; i < results; ++i) task_result_values(task)[i] = (Value){0};
    }
    if (reasons == TASK_REASON_VALUES) {
        ReasonPayload *diagnostics = task_reason_texts(task);
        diagnostics[0] = diagnostics[1] = (ReasonPayload){0};
    } else if (reasons == TASK_REASON_HEADERS) {
        const unsigned char **diagnostics = task_reason_headers(task);
        diagnostics[0] = diagnostics[1] = NULL;
    }
#else
    for (unsigned i = 0; i < count; ++i) task_values(task)[i] = retain(args[i]);
    for (unsigned i = 0; i < results; ++i) task_values(task)[count + i] = (Value){0};
#endif
    if (group->last) group->last->next = task;
    else group->first = task;
    group->last = task;
    *handle = (uintptr_t)task;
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
        task_clear_entry(task);
    }
#ifdef QS_THREADS
#ifdef QS_TASK_WORD_PACKETS
    if (transfer) task->transfer = (State *)(void *)(task_payload(task) + payload + reason_bytes +
#ifdef QS_TASK_NATIVE_OUTCOMES
                                                    native_bytes +
#endif
                                                    (task->budgeted ? sizeof(WorkBudget *) : 0));
#else
    if (transfer) task->transfer = (State *)(void *)((unsigned char *)(task_values(task) + count + results) +
                                                    (task->budgeted ? sizeof(WorkBudget *) : 0));
#endif
    if (threaded) task_queue(task);
#endif
    return OK;
}

#ifdef QS_TASK_WORD_PACKETS
#ifndef QS_TASK_WORD_ONLY
int rt_task_spawn_managed_raw(State *s, uint64_t *handle, Value *args, Entry entry, unsigned layout) {
    return spawn_task(s, handle, args, (TaskEntry){.value = entry}, layout, false
#ifdef QS_TASK_TYPED_DROPS
                      , NULL
#endif
#ifdef QS_TASK_NATIVE_OUTCOMES
                      , NULL
#endif
                      );
}
#endif

int rt_task_spawn_word_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout
#ifdef QS_TASK_TYPED_DROPS
                           , TaskResultTransfer result_transfer
#endif
                           ) {
#ifdef QS_TASK_WORD_ONLY
#ifdef QS_TASK_NATIVE_OUTCOMES
    return spawn_task(s, handle, args, (TaskEntry){.word = entry}, layout, true
#else
    return spawn_task(s, handle, args, entry, layout, true
#endif
#ifdef QS_TASK_TYPED_DROPS
                      , result_transfer
#endif
#ifdef QS_TASK_NATIVE_OUTCOMES
                      , NULL
#endif
                      );
#else
    return spawn_task(s, handle, args, (TaskEntry){.word = entry}, layout, true
#ifdef QS_TASK_TYPED_DROPS
                      , result_transfer
#endif
#ifdef QS_TASK_NATIVE_OUTCOMES
                      , NULL
#endif
                      );
#endif
}

#ifdef QS_TASK_NATIVE_OUTCOMES
int rt_task_spawn_native_outcome_raw(State *s, uint64_t *handle, const uint64_t *args, uintptr_t entry,
                                     unsigned layout, const NativeDiagnosticPlan *outcome) {
    if (!outcome) return failure(s, E_DENIED);
    return spawn_task(s, handle, args, (TaskEntry){.address = entry}, layout, true, NULL, outcome);
}

int rt_task_spawn_native_owned_text_outcome_raw(State *s, uint64_t *handle, const uint64_t *args, uintptr_t entry,
                                               unsigned layout, const NativeDiagnosticPlan *outcome) {
    if (!outcome || outcome->success_drop_kind != NATIVE_DIAGNOSTIC_DROP_TEXT || outcome->register_result ||
        task_result_count(layout, true) != 1) return failure(s, E_DENIED);
    return spawn_task(s, handle, args, (TaskEntry){.address = entry}, layout, true, rt_task_transfer_unique_text, outcome);
}

int rt_task_spawn_native_owned_list_outcome_raw(State *s, uint64_t *handle, const uint64_t *args, uintptr_t entry,
                                               unsigned layout, const NativeDiagnosticPlan *outcome) {
    if (!outcome || outcome->success_drop_kind != NATIVE_DIAGNOSTIC_DROP_LIST || outcome->register_result ||
        task_result_count(layout, true) != 2) return failure(s, E_DENIED);
    return spawn_task(s, handle, args, (TaskEntry){.address = entry}, layout, true, rt_thread_transfer_unique_list, outcome);
}
int rt_task_spawn_native_header_outcome_raw(State *s,uint64_t *handle,const uint64_t *args,
                                              const NativeHeaderResultEntry *entry,unsigned layout) {
    if (!entry || !entry->entry || !entry->plan || !entry->transfer ||
        !native_header_success(entry->plan) || entry->plan->register_result || task_result_count(layout,true)!=2)
        return failure(s,E_DENIED);
    return spawn_task(s,handle,args,(TaskEntry){.address=entry->entry},layout,true,entry->transfer,entry->plan);
}
#endif

static int task_result(State *s, Task *task, void *out TASK_TARGET_PARAM) {
#else
int rt_task_spawn_managed_raw(State *s, uint64_t *handle, Value *args, Entry entry, unsigned layout) {
    return spawn_value_task(s, handle, args, entry, layout);
}

static int task_result(State *s, Task *task, Value *out) {
#endif
#ifdef QS_THREADS
    if (task->share) {
        bool shared = task_shared(task, s);
        if (task->link.finish) share_unlink(task->share, &task->link);
        task->share = NULL;
        if (task->transfer && shared && share_adopt(s, task->transfer)) task->transfer = NULL;
    }
    if (task->transfer && !adopt_heap(s, task->transfer)) {
        task_discard(task);
        adopt_heap(s, task->transfer);
        return failure(s, E_MEMORY);
    }
#endif
    if (task->error.tag) {
#ifdef QS_TASK_WORD_PACKETS
#ifdef QS_TASK_UNIQUE_TEXT
        task_drop_unique_result(task);
#elif defined(QS_TASK_TYPED_DROPS)
        if (task->result_transfer) task->result_transfer(NULL, task_result_word(task));
        else if (!task_words(task))
            for (unsigned i = 0; i < task_results(task); ++i) release(task_result_values(task)[i]);
#else
        if (!task_words(task))
            for (unsigned i = 0; i < task_results(task); ++i) release(task_result_values(task)[i]);
#endif
#else
        for (unsigned i = 0; i < task->results; ++i) release(task_values(task)[task->arguments + i]);
#endif
        s->tag = task->error.tag;
        s->problem = task->error.problem;
        s->line = task->error.line;
#ifdef QS_TASK_WORD_PACKETS
        ReasonPayload *reasons = task_reason_texts(task);
        const unsigned char **headers = task_reason_headers(task);
#ifdef QS_TASK_NATIVE_OUTCOMES
        if (reasons &&
            (!copy_native_reason(reasons, target ? target->primary : NULL, target ? target->primary_bytes : 0) ||
             !copy_native_reason(reasons + 1, target ? target->secondary : NULL, target ? target->secondary_bytes : 0))) {
            release_reason_payload(reasons);
            release_reason_payload(reasons + 1);
            return failure(s, E_DENIED);
        }
#endif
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
#ifdef QS_TASK_UNIQUE_TEXT
        uint64_t *word = task_result_word(task);
        unsigned char *header = (unsigned char *)(uintptr_t)*word;
        rt_move_unique_whole_text(out, &header);
        *word = 0;
#elif defined(QS_TASK_WORD_ONLY)
#ifdef QS_TASK_TYPED_DROPS
        if (task->result_transfer) task->result_transfer(out, task_result_word(task));
        else
#endif
        for (unsigned i = 0; i < task_results(task); ++i) ((uint64_t *)out)[i] = task_result_word(task)[i];
#elif defined(QS_TASK_WORD_PACKETS)
        if (task_words(task)) {
#ifdef QS_TASK_TYPED_DROPS
            if (task->result_transfer) task->result_transfer(out, task_result_word(task));
            else
#endif
            for (unsigned i = 0; i < task_results(task); ++i) ((uint64_t *)out)[i] = task_result_word(task)[i];
        } else {
            Value *dest = out;
            for (unsigned i = 0; i < task_results(task); ++i) replace(dest + i, task_result_values(task)[i]);
        }
#else
        for (unsigned i = 0; i < task->results; ++i) replace(out + i, task_values(task)[task->arguments + i]);
#endif
    } else task_discard(task);
    return OK;
}

static int task_await_object(State *s, void *out, Task *task TASK_TARGET_PARAM) {
    TaskScope *group = s->tasks;
#ifdef QS_THREADS
    if (task_claim(task)) task_call(s, task, group->lane);
#else
    if (task_entry_present(task)) task_call(s, task, group->lane);
#endif
    if (task->previous) task->previous->next = task->next;
    else group->first = task->next;
    if (task->next) task->next->previous = task->previous;
    else group->last = task->previous;
#ifdef QS_TASK_WORD_PACKETS
    if (!task_words(task))
        for (Value *value = task_values(task), *past = task_result_values(task); value < past; ++value) release(*value);
    int status = task_result(s, task, out TASK_TARGET_ARG);
#else
    for (unsigned i = 0; i < task->arguments; ++i) release(task_values(task)[i]);
    int status = task_result(s, task, out TASK_TARGET_ARG);
#endif
    reclaim_local(allocation_of_payload(task));
    return status;
}

#ifdef QS_TASK_WORD_PACKETS
static inline bool task_admitted(State *s, const Task *task, bool word_out) {
    return s->tasks && task && task->scope == s->tasks && (word_out == task_words(task));
}

#ifdef QS_TASK_NATIVE_OUTCOMES
int rt_task_await_native_outcome_raw(State *s, uint64_t *out, uint64_t *handle, const NativeDiagnosticTarget *target, unsigned results) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, true) || !task->outcome || task_results(task) != results)
        return failure(s, E_DENIED);
    int status = task_await_object(s, out, task, target);
    *handle = 0;
    return status;
}
#endif

#ifndef QS_TASK_WORD_ONLY
int rt_task_await_managed_raw(State *s, Value *out, uint64_t *handle) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, false)) return failure(s, E_DENIED);
    int status = task_await_object(s, out, task TASK_DEFAULT_TARGET);
    *handle = 0;
    return status;
}
#endif

#ifdef QS_TASK_UNIQUE_TEXT
int rt_task_await_unique_text_raw(State *s, unsigned char **out, uint64_t *handle) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, true)) return failure(s, E_DENIED);
    int status = task_await_object(s, out, task TASK_DEFAULT_TARGET);
    *handle = 0;
    return status;
}
#else
#ifdef QS_TASK_TYPED_DROPS
int rt_task_await_typed_unique_text_raw(State *s, unsigned char **out, uint64_t *handle) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, true) || !task->result_transfer)
        return failure(s, E_DENIED);
    int status = task_await_object(s, out, task TASK_DEFAULT_TARGET);
    *handle = 0;
    return status;
}
#endif
TaskWord rt_task_await_word_raw(State *s, uint64_t *handle) {
    TaskWord result = {0};
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, true) || task_results(task) != 1
#ifdef QS_TASK_TYPED_DROPS
        || task->result_transfer
#endif
        ) {
        result.status = (unsigned)failure(s, E_DENIED);
        return result;
    }
    result.status = (unsigned)task_await_object(s, &result.bits, task TASK_DEFAULT_TARGET);
    *handle = 0;
    return result;
}
#endif

#if !defined(QS_TASK_WORD_ONLY) || defined(QS_TASK_MULTI_WORDS)
int rt_task_await_packet_raw(State *s, uint64_t *out, uint64_t *handle, unsigned results) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!task_admitted(s, task, true) || task_results(task) != results
#ifdef QS_TASK_TYPED_DROPS
        || task->result_transfer
#endif
        ) return failure(s, E_DENIED);
    int status = task_await_object(s, out, task TASK_DEFAULT_TARGET);
    *handle = 0;
    return status;
}
#endif
#else
int rt_task_await_managed_raw(State *s, Value *out, uint64_t *handle) {
    Task *task = (Task *)(uintptr_t)*handle;
    if (!s->tasks || !task || task->scope != s->tasks) return failure(s, E_DENIED);
    int status = task_await_object(s, out, task TASK_DEFAULT_TARGET);
    *handle = 0;
    return status;
}
#endif
