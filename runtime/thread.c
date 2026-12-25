#include "pages.h"
#include "native_machine.h"
#include "task_layout.h"
#include "native_task_outcome.h"
#include "sim.h"
#include "thread_span_layout.h"

#ifdef QS_THREADS

enum { GUARD_BYTES = 4096, NAME_BYTES = 16 };

typedef struct {
    uint64_t group_link;
    State local;
    Machine machine;
    ThreadEntry entry;
    size_t bytes;
    unsigned tid, setup, complete, arguments, results, core;
    char name[NAME_BYTES];
    _Alignas(uint64_t) unsigned char payload[];
} Worker;

_Static_assert(offsetof(Worker, group_link) == 0, "native thread group link");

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

static unsigned worker_arguments(const Worker *w) {
    return task_argument_count(w->arguments);
}

static bool worker_words(const Worker *w) {
    return (w->arguments & TASK_WORDS) != 0;
}

static inline unsigned char *worker_payload(Worker *w, bool typed) {
    return w->payload + (typed ? sizeof(TaskResultTransfer) : 0);
}

static inline Value *worker_values(Worker *w, bool typed) {
    return (Value *)(void *)worker_payload(w, typed);
}

static inline uint64_t *worker_word_values(Worker *w, bool typed) {
    return (uint64_t *)(void *)worker_payload(w, typed);
}

static inline TaskResultTransfer worker_transfer(Worker *w) {
    TaskResultTransfer transfer;
    __builtin_memcpy(&transfer, w->payload, sizeof(transfer));
    return transfer;
}

static inline PackedList *worker_taken_span(Worker *w) {
    return (PackedList *)(void *)(worker_payload(w, true) +
            task_payload_bytes(worker_arguments(w), w->results, true));
}

static inline const NativeDiagnosticPlan *worker_plan(Worker *w) {
    const NativeDiagnosticPlan *plan;
    __builtin_memcpy(&plan, w->payload, sizeof(plan));
    return plan;
}

static inline unsigned char *worker_diagnostics(Worker *w) {
    return worker_payload(w, true) + task_payload_bytes(worker_arguments(w), w->results, true);
}

static inline __attribute__((always_inline)) void run_worker(Worker *w, bool words, bool typed, bool take_span, bool native) {
    if (needs_setup(w)) {
        int status = configure(w);
        __atomic_store_n(&w->setup, status ? 2 : 1, __ATOMIC_RELEASE);
        linux_call(202, (long)(uintptr_t)&w->setup, 1, 1, 0, 0, 0);
        if (status) return;
    }
    unsigned count = worker_arguments(w);
    if (words) {
        uint64_t *packet = worker_word_values(w, typed);
        if (native) call_native_task_outcome(&w->local, worker_plan(w), (uintptr_t)w->entry.word,
                                            packet, packet + count, worker_diagnostics(w));
        else w->entry.word(&w->local, packet + count, packet);
    } else {
        Value *packet = worker_values(w, typed);
        w->entry.value(&w->local, packet + count, packet);
    }
    // A failed frame entry never takes the launch owner. Drop that
    // remaining staging home before publishing completion; a successful
    // prologue has already moved and cleared it.
    if (take_span) rt_drop_unique_packed(worker_taken_span(w));
    if (w->local.parallel) w->local.stop_parallel(&w->local);
    __atomic_store_n(&w->complete, 1, __ATOMIC_RELEASE);
}

static void run_thread_values(Worker *w) {
    run_worker(w, false, false, false, false);
}

static void run_thread_words(Worker *w) {
    run_worker(w, true, false, false, false);
}

static void run_typed_thread_values(Worker *w) {
    run_worker(w, false, true, false, false);
}

static void run_typed_thread_words(Worker *w) {
    run_worker(w, true, true, false, false);
}

static void run_typed_thread_taken_span_words(Worker *w) {
    run_worker(w, true, true, true, false);
}

static void run_native_outcome_thread_words(Worker *w) {
    run_worker(w, true, true, false, true);
}

static inline void discard_taken_span(State *parent, Worker *w) {
    rt_drop_unique_packed(worker_taken_span(w));
    // No worker is running (launch failed or setup failed and was
    // joined). Return its allocator's now-empty pages before unmapping.
    (void)adopt_heap(parent, &w->local);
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

static Worker *workspace(State *s, unsigned arguments, unsigned results, size_t stack, size_t payload, bool marked) {
    size_t data_bytes = sizeof(Worker) + payload;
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
    w->arguments = arguments | (marked ? TASK_WORDS : 0);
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

static inline void drop_arguments(Worker *w, bool typed) {
    Value *values = worker_values(w, typed);
    for (unsigned i = 0; i < worker_arguments(w); ++i) release(values[i]);
}

static inline __attribute__((always_inline)) int start_worker(State *s, uint64_t *handle, const void *input,
                                                                 ThreadEntry entry, uint64_t layout,
                                                                 const ThreadOptions *options, bool words, bool mixed, bool typed, bool spans, bool take_span,
                                                                 const NativeDiagnosticPlan *plan) {
    if (s->region || s->request || s->authority) return failure(s, E_DENIED);
    unsigned count = task_argument_count((unsigned)layout);
    ThreadSpanLayout span = {0};
    if (spans) {
        if (!words || !thread_span_launch_decode(count, &span)) return failure(s, E_DENIED);
        count = span.count;
    }
    bool descriptor = typed && ((unsigned)layout & TASK_STATE);
    unsigned results = ((unsigned)layout & ~(TASK_WORDS | (typed ? TASK_STATE : 0))) >> 16;
    TaskResultTransfer transfer = NULL;
    if (descriptor) {
        // The compiler pairs the transfer callback with its native result
        // shape; this boundary only validates the bounded word packet.
        if (!words || !results || !entry.typed || !entry.typed->entry || !entry.typed->transfer)
            return failure(s, E_DENIED);
        transfer = entry.typed->transfer;
        entry.word = entry.typed->entry;
    }
    if ((plan && (!native_task_plan_valid(plan, results) || !words || !typed || spans)) ||
        (words ? !entry.word || results > TASK_MAX_WORD_CELLS : !entry.value))
        return failure(s, E_DENIED);
    size_t stack = layout >> 32;
    uint64_t core = UINT64_MAX;
    uint64_t name_bytes = options ? options->name_bytes : 0;
    if (options) {
        if (name_bytes >= NAME_BYTES) return failure(s, E_LONG);
        for (uint64_t i = 0; i < name_bytes; ++i)
            if (!options->name[i]) return failure(s, E_ENCODING);
        if (options->stack) stack = options->stack;
        if (options->core != UINT64_C(1) << 32) {
            core = options->core;
            if (core >= THREAD_CORES) return failure(s, E_DENIED);
        }
    }
    if (!stack || stack > MAX_STACK) return failure(s, E_MEMORY);
    stack = (stack + 15) & ~(size_t)15;
    drain_heap(s);
    // The launcher supplies a pointer/count pair. A taken parameter
    // instead receives the address of its two-word unique staging home.
    // Compact the argument packet by one word before the worker sees it.
    unsigned worker_count = take_span ? thread_span_taken_count(span) : count;
    size_t payload = task_payload_bytes(worker_count, results, words) + (typed ? sizeof(transfer) : 0) + task_native_bytes(plan);
    size_t span_bytes = 0;
    if (span.width) {
        const uint64_t *args = input;
        if (!thread_span_payload_size(payload, args[span.index + 1], span.width, &span_bytes))
            return failure(s, E_MEMORY);
        if (span_bytes && !args[span.index]) return failure(s, E_DENIED);
    }
    Worker *w = workspace(s, worker_count, results, stack,
                          payload + (take_span ? sizeof(PackedList) : span_bytes), mixed && words);
    if (!w) return failure(s, E_MEMORY);
    if (plan) __builtin_memcpy(w->payload, &plan, sizeof(plan));
    else if (typed) __builtin_memcpy(w->payload, &transfer, sizeof(transfer));
    if (words) {
        const uint64_t *args = input;
        uint64_t *packet = worker_word_values(w, typed);
        if (take_span) {
            PackedList *owner = worker_taken_span(w);
            // Allocate in the child's allocator, never the concurrently
            // active parent's. Exactly one data copy creates the worker's
            // independent list; no shared reference or owner flag exists.
            Allocation *allocation = span_bytes ? acquire_unique(&w->local, span_bytes) : NULL;
            if (span_bytes && !allocation) {
                discard_taken_span(s, w);
                worker_unmap(s, w, w->bytes);
                return failure(s, E_MEMORY);
            }
            if (span_bytes) move_bytes(allocation->data, (const void *)(uintptr_t)args[span.index], span_bytes);
            *owner = (PackedList){allocation, args[span.index + 1]};
            for (unsigned i = 0; i < span.index; ++i) packet[i] = args[thread_span_taken_source(span, i)];
            packet[span.index] = (uintptr_t)owner;
            for (unsigned i = span.index + 1; i < worker_count; ++i) packet[i] = args[thread_span_taken_source(span, i)];
        } else for (unsigned i = 0; i < count; ++i) packet[i] = args[i];
        if (span.width && !take_span) {
            // The scalar rest packet is an independent value, formed
            // in the launcher's stack frame. Copy its cells directly
            // into the worker workspace before the new thread exists.
            // The mapping owns their lifetime; no reference is retained.
            unsigned char *data = w->payload + payload;
            if (span_bytes) move_bytes(data, (const void *)(uintptr_t)args[span.index], span_bytes);
            packet[span.index] = span_bytes ? (uintptr_t)data : 0;
        }
    } else {
        const Value *args = input;
        Value *packet = worker_values(w, typed);
        for (unsigned i = 0; i < count; ++i) {
            if (!publish_value(args[i])) {
                worker_unmap(s, w, w->bytes);
                return failure(s, E_DENIED);
            }
        }
        for (unsigned i = 0; i < count; ++i) packet[i] = retain(args[i]);
    }
    for (uint64_t i = 0; i < name_bytes; ++i) w->name[i] = (char)options->name[i];
    w->core = (unsigned)core;
    w->entry = entry;
    long status = start_thread(w, (unsigned char *)(void *)w + w->bytes, &w->tid,
                               plan ? run_native_outcome_thread_words :
                               take_span ? run_typed_thread_taken_span_words :
                               typed ? (words ? run_typed_thread_words : run_typed_thread_values) :
                                       (words ? run_thread_words : run_thread_values));
    if (status < 0) {
        if (take_span) discard_taken_span(s, w);
        if (!words) drop_arguments(w, typed);
        worker_unmap(s, w, w->bytes);
        return failure(s, status == -1 || status == -13 ? E_DENIED : E_MEMORY);
    }
    if (needs_setup(w)) {
        unsigned setup;
        while (!(setup = __atomic_load_n(&w->setup, __ATOMIC_ACQUIRE)))
            linux_call(202, (long)(uintptr_t)&w->setup, 0, 0, 0, 0, 0);
        if (setup != 1) {
            wait_thread(w);
            if (take_span) discard_taken_span(s, w);
            if (!words) drop_arguments(w, typed);
            worker_unmap(s, w, w->bytes);
            return failure(s, E_DENIED);
        }
    }
    *handle = (uintptr_t)w;
    return OK;
}

int rt_thread_start(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                    const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, ((unsigned)layout & TASK_WORDS) != 0, true, false, false, false, NULL);
}

int rt_thread_start_words(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                          const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, true, false, false, false, false, NULL);
}

int rt_thread_start_typed(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                          const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, ((unsigned)layout & TASK_WORDS) != 0, true, true, false, false, NULL);
}

int rt_thread_start_typed_words(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                                const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, true, false, true, false, false, NULL);
}

int rt_thread_start_span_words(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                               const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, true, true, false, true, false, NULL);
}

int rt_thread_start_typed_span_words(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                                     const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, true, true, true, true, false, NULL);
}

int rt_thread_start_taken_span_words(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout,
                                     const ThreadOptions *options) {
    return start_worker(s, handle, args, entry, layout, options, true, true, true, true, true, NULL);
}

int rt_thread_start_native_outcome_words(State *s, uint64_t *handle, const uint64_t *args,
                                          const NativeDiagnosticEntry *entry, uint64_t layout,
                                          const ThreadOptions *options) {
    if (!entry || !entry->plan || !entry->entry) return failure(s, E_DENIED);
    return start_worker(s, handle, args, (ThreadEntry){.word = (WordEntry)entry->entry}, layout,
                        options, true, false, true, false, false, entry->plan);
}

static inline __attribute__((always_inline)) int join_native_outcome_words(State *s, uint64_t *out, uint64_t *handle,
                                         const NativeDiagnosticTarget *target, bool managed, bool header_result) {
    Worker *w = (Worker *)(uintptr_t)*handle;
    wait_thread(w);
    State *child = &w->local;
    unsigned status = E_PANICKED;
    bool complete = __atomic_load_n(&w->complete, __ATOMIC_ACQUIRE);
    bool panicked = !complete || child->tag == PANIC;
    bool adopted = !panicked && adopt_heap(s, child);
    const NativeDiagnosticPlan *plan=worker_plan(w);
    bool header=header_result && native_header_success(plan);
    TaskResultTransfer transfer=managed && !header ? native_worker_transfer(plan) : NULL;
    uint64_t *words = worker_word_values(w, true) + worker_arguments(w);
    void *destination=adopted && !child->tag ? out : NULL;
    if (header) {
        unsigned kind=plan->success_drop_kind;
        if (kind==NATIVE_DIAGNOSTIC_DROP_LIST) rt_thread_transfer_unique_list(destination,words);
        else if (kind==NATIVE_DIAGNOSTIC_DROP_HEADER_LIST) rt_transfer_owned_header_result(destination,words);
        else rt_transfer_header_result_pattern(destination,words,kind-NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE);
    } else if (transfer) transfer(destination,words);
    if (adopted && child->tag) {
        if (copy_native_reason(&child->reason, target ? target->primary : NULL, target ? target->primary_bytes : 0) &&
            copy_native_reason(&child->secondary.reason, target ? target->secondary : NULL, target ? target->secondary_bytes : 0)) {
            s->tag = child->tag;
            s->problem = child->problem;
            if (child->line) s->line = child->line;
            replace_reason_payload(&s->reason, child->reason);
            release_reason_payload(&s->secondary.reason);
            s->secondary = child->secondary;
            child->reason = (ReasonPayload){0};
            child->secondary = (Diagnostic){0};
            status = 0;
        } else status = E_DENIED;
    } else if (adopted) {
        if (out && !transfer && !header) for (unsigned j = 0; j < w->results; ++j) out[j] = words[j];
        status = 0;
    } else if (!panicked) status = E_MEMORY;
    release_reason_payload(&child->reason);
    release_reason_payload(&child->secondary.reason);
    if (!adopted) (void)adopt_heap(s, child);
    *handle = 0;
    worker_unmap(s, w, w->bytes);
    return status ? failure(s, (Reason)status) : (int)s->tag;
}

int rt_thread_join_native_outcome_words(State *s, uint64_t *out, uint64_t *handle,
                                       const NativeDiagnosticTarget *target) {
    return join_native_outcome_words(s, out, handle, target, false,false);
}

int rt_thread_join_native_managed_outcome_words(State *s, uint64_t *out, uint64_t *handle,
                                               const NativeDiagnosticTarget *target) {
    return join_native_outcome_words(s, out, handle, target, true,false);
}

int rt_thread_join_native_header_outcome_words(State *s,uint64_t *out,uint64_t *handle,
                                                const NativeDiagnosticTarget *target) {
    return join_native_outcome_words(s,out,handle,target,true,true);
}

static inline __attribute__((always_inline)) int collect(State *s, Worker *w, void *out, bool words, bool typed) {
    State *child = &w->local;
    unsigned count = worker_arguments(w);
    if (!words) drop_arguments(w, typed);
    bool panicked = child->tag == PANIC;
    if (!words && !out) {
        Value *values = worker_values(w, typed);
        for (unsigned i = 0; i < w->results; ++i) release(values[count + i]);
        w->results = 0;
    }
    bool taken = !panicked && adopt_heap(s, child);
    if (words) {
        if (typed && worker_transfer(w))
            worker_transfer(w)(taken && !child->tag ? out : NULL, worker_word_values(w, typed) + count);
        else if (taken && !child->tag && out) {
            uint64_t *values = worker_word_values(w, typed), *result = out;
            for (unsigned i = 0; i < w->results; ++i) result[i] = values[count + i];
        }
    } else {
        Value *values = worker_values(w, typed), *result = out;
        for (unsigned i = 0; i < w->results; ++i) {
            if (taken && !child->tag && out) replace(result + i, values[count + i]);
            else release(values[count + i]);
        }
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

static inline __attribute__((always_inline)) int join_worker(State *s, void *out, uint64_t *handle,
                                                               Worker *w, bool words, bool typed) {
    wait_thread(w);
    int status;
    if (__atomic_load_n(&w->complete, __ATOMIC_ACQUIRE)) status = collect(s, w, out, words, typed);
    else status = failure(s, E_PANICKED);
    *handle = 0;
    worker_unmap(s, w, w->bytes);
    return status;
}

int rt_thread_join(State *s, void *out, uint64_t *handle) {
    Worker *w = (Worker *)(uintptr_t)*handle;
    return join_worker(s, out, handle, w, worker_words(w), false);
}

int rt_thread_join_words(State *s, void *out, uint64_t *handle) {
    Worker *w = (Worker *)(uintptr_t)*handle;
    return join_worker(s, out, handle, w, true, false);
}

int rt_thread_join_typed(State *s, void *out, uint64_t *handle) {
    Worker *w = (Worker *)(uintptr_t)*handle;
    return join_worker(s, out, handle, w, worker_words(w), true);
}

int rt_thread_join_typed_words(State *s, void *out, uint64_t *handle) {
    Worker *w = (Worker *)(uintptr_t)*handle;
    return join_worker(s, out, handle, w, true, true);
}

int rt_thread_cleanup(State *s, void *out, void *opaque) {
    return s->join(s, out, (uint64_t *)(void *)opaque);
}

#endif
