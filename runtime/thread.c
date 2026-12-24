#include "pages.h"
#include "native_machine.h"
#include "outcome_worker.h"

#ifdef QS_THREADS

enum { GUARD_BYTES = 4096, NAME_BYTES = 16, RETURNED = 1, RETURNED_OUTCOME };

typedef struct {
    Value link;
    State local;
    Machine machine;
    Entry entry;
    size_t bytes;
    unsigned tid, setup, complete, arguments, results, core;
    char name[NAME_BYTES];
    Value values[];
} Worker;

long start_thread(Worker *worker, unsigned char *stack, unsigned *tid, void (*run)(Worker *));

static int configure(Worker *w) {
    if (w->core != UINT32_MAX) {
        uint64_t cpus[THREAD_CORES / 64];
        for (size_t j = 0; j < THREAD_CORES / 64; ++j) cpus[j] = 0;
        cpus[w->core / 64] = UINT64_C(1) << (w->core % 64);
        if (linux_call(203, 0, sizeof(cpus), (long)(uintptr_t)cpus, 0, 0, 0) < 0)
            return failure(&w->local, E_DENIED);
    }
    if (w->name[0] && linux_call(157, 15, (long)(uintptr_t)w->name, 0, 0, 0, 0) < 0)
        return failure(&w->local, E_DENIED);
    return OK;
}

static bool needs_setup(Worker *w) {
    return w->core != UINT32_MAX || w->name[0];
}

static WorkerOutcome *worker_outcome(Worker *w) {
    return (WorkerOutcome *)(void *)(w->values + w->arguments + w->results);
}

static inline __attribute__((always_inline)) void run_worker(Worker *w, unsigned returned) {
    if (needs_setup(w)) {
        int status = configure(w);
        __atomic_store_n(&w->setup, status ? 2 : 1, __ATOMIC_RELEASE);
        linux_call(202, (long)(uintptr_t)&w->setup, 1, 1, 0, 0, 0);
        if (status) return;
    }
    if (returned == RETURNED_OUTCOME) {
        WorkerOutcome *outcome = worker_outcome(w);
        outcome->status = call_outcome(w->entry, &w->local, w->values + w->arguments, w->values, outcome->payload);
    } else w->entry(&w->local, w->values + w->arguments, w->values);
    if (w->local.parallel) w->local.stop_parallel(&w->local);
    __atomic_store_n(&w->complete, returned, __ATOMIC_RELEASE);
}

static void run_thread(Worker *w) {
    run_worker(w, RETURNED);
}

static void run_outcome(Worker *w) {
    run_worker(w, RETURNED_OUTCOME);
}

static void wait_thread(Worker *w) {
    unsigned tid;
    while ((tid = __atomic_load_n(&w->tid, __ATOMIC_ACQUIRE)))
        linux_call(202, (long)(uintptr_t)&w->tid, 0, tid, 0, 0, 0);
}

void worker_unmap(State *s, void *ptr, size_t bytes) {
    if (ptr) linux_call(11, (long)(uintptr_t)ptr, (long)bytes, 0, 0, 0, 0);
    __atomic_fetch_sub(&heap_root(s)->thread_bytes, bytes, __ATOMIC_RELAXED);
}

void *worker_map(State *s, size_t bytes) {
    State *root = heap_root(s);
    size_t previous = __atomic_load_n(&root->thread_bytes, __ATOMIC_RELAXED);
    do {
        if (bytes > MAX_HEAP - previous) return NULL;
    } while (!__atomic_compare_exchange_n(&root->thread_bytes, &previous, previous + bytes, true,
                                           __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    long base = linux_call(9, 0, (long)bytes, 3, 34, -1, 0);
    if (base <= 0) {
        if (!base) linux_call(11, 0, (long)bytes, 0, 0, 0, 0);
        __atomic_fetch_sub(&root->thread_bytes, bytes, __ATOMIC_RELAXED);
        return NULL;
    }
    return (void *)(uintptr_t)base;
}

static inline __attribute__((always_inline)) Worker *workspace(State *s, unsigned arguments, unsigned results,
                                                               size_t stack, const WorkerPlan *plan) {
    size_t data_bytes = sizeof(Worker) + (arguments + results) * sizeof(Value);
    if (plan) data_bytes += sizeof(WorkerOutcome) + plan->bytes;
    size_t offset = (data_bytes + GUARD_BYTES - 1) & ~(size_t)(GUARD_BYTES - 1);
    size_t bytes = offset + GUARD_BYTES + STACK_RECOVERY + stack;
    Worker *w = worker_map(s, bytes);
    if (!w) return NULL;
    if (linux_call(10, (long)(uintptr_t)w + (long)offset, GUARD_BYTES, 0, 0, 0, 0) < 0) {
        worker_unmap(s, w, bytes);
        return NULL;
    }
    State *root = heap_root(s);
    w->bytes = bytes;
    w->arguments = arguments;
    w->results = results;
    w->local.root = root;
#ifdef QS_NUMA
    w->local.pages.policy = current_cache(s)->policy;
#endif
    w->local.limit = available_heap(s);
    w->local.stack_limit = stack;
    w->local.cpu = s->cpu;
    w->local.facilities = s->facilities;
    w->local.targets = s->targets;
    w->local.spawn = s->spawn;
    w->local.join = s->join;
    if (s->machine) {
        move_bytes(&w->machine, s->machine, sizeof(Machine));
        w->local.machine = &w->machine;
    }
    return w;
}

static void drop_arguments(Worker *w) {
    for (unsigned i = 0; i < w->arguments; ++i) release(w->values[i]);
}

static inline __attribute__((always_inline)) int start_worker(State *s, void *handle, Value *args, Entry entry,
                                                              uint64_t layout, const Value *options, const WorkerPlan *plan) {
    if (s->region || s->request || s->authority) return failure(s, E_DENIED);
    unsigned count = layout & UINT16_MAX;
    unsigned results = (layout >> 16) & UINT16_MAX;
    size_t stack = layout >> 32;
    uint64_t core = UINT64_MAX;
    Value name = {0};
    if (options) {
        name = options[0];
        if ((uint64_t)name.length >= NAME_BYTES) return failure(s, E_LONG);
        for (int64_t i = 0; i < name.length; ++i)
            if (!data(name)[name.stride * i]) return failure(s, E_ENCODING);
        if (options[1].bits) stack = options[1].bits;
        if (options[2].bits != UINT64_C(1) << 32) {
            core = options[2].bits;
            if (core >= THREAD_CORES) return failure(s, E_DENIED);
        }
    }
    if (!stack || stack > MAX_STACK) return failure(s, E_MEMORY);
    stack = (stack + 15) & ~(size_t)15;
    drain_heap(s);
    Worker *w = workspace(s, count, results, stack, plan);
    if (!w) return failure(s, E_MEMORY);
    for (unsigned i = 0; i < count; ++i) {
        if (!publish_value(args[i])) {
            worker_unmap(s, w, w->bytes);
            return failure(s, E_DENIED);
        }
    }
    for (unsigned i = 0; i < count; ++i) w->values[i] = retain(args[i]);
    for (int64_t i = 0; i < name.length; ++i) w->name[i] = (char)data(name)[name.stride * i];
    w->core = (unsigned)core;
    w->entry = entry;
    if (plan) worker_outcome(w)->plan = plan;
    long status = start_thread(w, (unsigned char *)(void *)w + w->bytes, &w->tid, plan ? run_outcome : run_thread);
    if (status < 0) {
        drop_arguments(w);
        worker_unmap(s, w, w->bytes);
        return failure(s, status == -1 || status == -13 ? E_DENIED : E_MEMORY);
    }
    if (needs_setup(w)) {
        unsigned setup;
        while (!(setup = __atomic_load_n(&w->setup, __ATOMIC_ACQUIRE)))
            linux_call(202, (long)(uintptr_t)&w->setup, 0, 0, 0, 0, 0);
        if (setup != 1) {
            wait_thread(w);
            drop_arguments(w);
            worker_unmap(s, w, w->bytes);
            return failure(s, E_DENIED);
        }
    }
    if (plan) *(uint64_t *)handle = (uintptr_t)w;
    else replace(handle, number((uintptr_t)w));
    return OK;
}

int rt_thread_start(State *s, Value *handle, Value *args, Entry entry, uint64_t layout, const Value *options) {
    return start_worker(s, handle, args, entry, layout, options, NULL);
}

int rt_thread_start_outcome(State *s, uint64_t *handle, Value *args, Entry entry, const WorkerPlan *plan, const Value *options) {
    return start_worker(s, handle, args, entry, plan->layout, options, plan);
}

static inline __attribute__((always_inline)) int collect(State *s, Worker *w, Value *out) {
    State *child = &w->local;
    drop_arguments(w);
    bool panicked = child->tag == PANIC;
    if (!out) {
        for (unsigned i = 0; i < w->results; ++i) release(w->values[w->arguments + i]);
        w->results = 0;
    }
    bool taken = !panicked && adopt_heap(s, child);
    for (unsigned i = 0; i < w->results; ++i) {
        Value result = w->values[w->arguments + i];
        if (taken && !child->tag && out) replace(out + i, result);
        else release(result);
    }
    if (!taken || !child->tag) {
        release_reason_payload(&child->reason);
        release_reason_payload(&child->secondary.reason);
        if (!taken) {
            adopt_heap(s, child);
            return failure(s, panicked ? E_PANICKED : E_MEMORY);
        }
        return OK;
    }
    s->tag = child->tag;
    s->problem = child->problem;
    if (child->line) s->line = child->line;
    replace_reason_payload(&s->reason, child->reason);
    release_reason_payload(&s->secondary.reason);
    s->secondary = child->secondary;
    return (int)s->tag;
}

int rt_thread_join(State *s, Value *out, Value *handle) {
    Worker *w = (Worker *)(uintptr_t)handle->bits;
    wait_thread(w);
    int status;
    if (__atomic_load_n(&w->complete, __ATOMIC_ACQUIRE)) status = collect(s, w, out);
    else status = failure(s, E_PANICKED);
    *handle = (Value){0};
    worker_unmap(s, w, w->bytes);
    return status;
}

static uint64_t collect_outcome(State *s, Worker *w, Value *out, unsigned bytes, unsigned char *payload) {
    WorkerOutcome *outcome = worker_outcome(w);
    bool typed = __atomic_load_n(&w->complete, __ATOMIC_ACQUIRE) == RETURNED_OUTCOME && typed_failure(outcome->status);
    uint64_t status = typed ? outcome->status : OUTCOME_OK_TAG;
    bool delivered = typed && payload && outcome_tag_family((uint16_t)status) == ERROR;
    if (typed && !delivered) w->local.reason = discard_outcome(outcome);
    unsigned plain = (unsigned)collect(s, w, out);
    if (!delivered) return plain;
    if (s->problem != E_CUSTOM) { // The parent has no room for the payload's heap.
        release_outcome_cells(outcome->payload, outcome_status_owned(status));
        adopt_heap(s, &w->local);
        return plain;
    }
    move_bytes(payload, outcome->payload, bytes);
    return status;
}

uint64_t rt_thread_join_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload) {
    Worker *w = (Worker *)(uintptr_t)*handle;
    wait_thread(w);
    uint64_t status;
    if (__atomic_load_n(&w->complete, __ATOMIC_ACQUIRE)) status = collect_outcome(s, w, out, bytes, payload);
    else status = (unsigned)failure(s, E_PANICKED);
    *handle = 0;
    worker_unmap(s, w, w->bytes);
    return status;
}

int rt_thread_drop_outcome(State *s, Value *out, Value *handle) {
    return (int)rt_thread_join_outcome(s, out, &handle->bits, 0, NULL);
}

#endif
