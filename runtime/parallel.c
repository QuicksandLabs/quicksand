#include "runtime.h"
#include "parallel_packet_layout.h"
#include "task_layout.h"

#ifdef QS_THREADS

enum { IDLE, RUN, RETIRE, PARKED = 4, BATCH = 16 };

typedef struct Lane Lane;

typedef struct {
    void (*execute)(State *, Lane *);
    uint64_t first, length, span, bias, chunks;
    Type type;
    unsigned inputs;
    bool adaptive;
    uint64_t next;
} Job;

typedef struct {
    Job job;
    Entry kernel;
    Value *args, output;
} ValueJob;

typedef struct {
    Job job;
    WordEntry kernel;
    const uint64_t *args, *output;
} WordJob;

struct Lane {
    _Alignas(PAR_ALIGNMENT) unsigned command;
    unsigned core;
    size_t stack;
    uint64_t handle;
    Job *job;
    uint64_t begin, end, failed;
    Diagnostic diagnostic;
    uint64_t results[BATCH];
};

typedef struct ParallelPool {
    size_t bytes;
    unsigned capacity, active;
    Lane lanes[];
} ParallelPool;

static unsigned await_change(unsigned *word, unsigned value) {
    for (;;) {
        unsigned state = __atomic_load_n(word, __ATOMIC_ACQUIRE);
        if ((state & ~PARKED) != value) return state & ~PARKED;
        if (state == value && !__atomic_compare_exchange_n(word, &state, value | PARKED, false,
                                                           __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
        linux_call(202, (long)(uintptr_t)word, 128, value | PARKED, 0, 0, 0);
    }
}

static void signal_lane(unsigned *word, unsigned value) {
    if (__atomic_exchange_n(word, value, __ATOMIC_RELEASE) & PARKED)
        linux_call(202, (long)(uintptr_t)word, 129, 1, 0, 0, 0);
}

static void lane_failure(State *s, Lane *lane, uint64_t part) {
    lane->failed = part;
    lane->diagnostic = (Diagnostic){s->tag, s->line, s->problem, false, s->reason};
    s->tag = s->problem = 0;
    s->reason = (ReasonPayload){0};
    release_reason_payload(&s->secondary.reason);
    s->secondary = (Diagnostic){0};
}

static uint64_t chunk_size(Job *job, uint64_t part, uint64_t *first) {
    uint64_t offset;
    uint64_t size = parallel_chunk_extent(job->length, job->span, job->bias, part, &offset);
    *first = job->first + offset;
    return size;
}

static void execute_values(State *s, Lane *lane) {
    Job *job = lane->job;
    ValueJob *values = (ValueJob *)job;
    Value args[PAR_ARGUMENTS];
    move_bytes((unsigned char *)args, (const unsigned char *)values->args, job->inputs * sizeof(Value));
    for (unsigned i = 2; i < job->inputs; ++i) args[i].owner = NULL;
    if (job->type) args[job->inputs] = values->output;
    lane->failed = UINT64_MAX;
    for (uint64_t part = lane->begin;;) {
        if (job->adaptive) part = __atomic_fetch_add(&job->next, 1, __ATOMIC_RELAXED);
        if (part >= lane->end) break;
        uint64_t first, size = chunk_size(job, part, &first);
        args[0] = number(first);
        args[1] = number(first + size - 1);
        Value result = {0};
        int status = values->kernel(s, &result, args);
        if (status) {
            lane_failure(s, lane, part);
            release(result);
            break;
        }
        if (job->type && !(job->type & LIST)) lane->results[part - lane->begin] = result.bits;
        ++part;
    }
}

static inline __attribute__((always_inline)) void execute_word_job(State *s, Lane *lane, bool output) {
    Job *job = lane->job;
    WordJob *words = (WordJob *)job;
    uint64_t args[PAR_WORD_ARGUMENTS];
    for (unsigned i = 2; i < job->inputs; ++i) args[i] = words->args[i];
    if (output) {
        args[job->inputs] = words->output[0];
        args[job->inputs + 1] = words->output[1];
    } else if (job->type) args[job->inputs] = 0;
    lane->failed = UINT64_MAX;
    for (uint64_t part = lane->begin;;) {
        if (job->adaptive) part = __atomic_fetch_add(&job->next, 1, __ATOMIC_RELAXED);
        if (part >= lane->end) break;
        uint64_t size = chunk_size(job, part, &args[0]);
        args[1] = args[0] + size - 1;
        uint64_t result = 0;
        if (words->kernel(s, &result, args)) {
            lane_failure(s, lane, part);
            break;
        }
        if (!output && job->type) lane->results[part - lane->begin] = result;
        ++part;
    }
}

static void execute_words(State *s, Lane *lane) {
    execute_word_job(s, lane, false);
}

static void execute_output_words(State *s, Lane *lane) {
    execute_word_job(s, lane, true);
}

static int parallel_worker(State *s, uint64_t *output, const uint64_t *input) {
    (void)output;
    Lane *lane = (Lane *)(uintptr_t)*input;
    while (await_change(&lane->command, IDLE) == RUN) {
        lane->job->execute(s, lane);
        signal_lane(&lane->command, IDLE);
    }
    return OK;
}

static int retire(State *s, Lane *lane) {
    signal_lane(&lane->command, RETIRE);
    int status = s->join(s, NULL, &lane->handle);
    lane->stack = 0;
    lane->command = IDLE;
    return status;
}

static void stop(State *s) {
    ParallelPool *pool = s->parallel;
    for (unsigned i = 0; i < pool->active; ++i)
        if (pool->lanes[i].stack) retire(s, pool->lanes + i);
    worker_unmap(s, pool, pool->bytes);
    s->parallel = NULL;
    s->stop_parallel = NULL;
}

static int make_pool(State *s) {
    uint64_t n = s->parallelism ? s->parallelism : rt_available_native(s);
    if (!n || n > THREAD_CORES) return failure(s, E_DENIED);
    size_t bytes = sizeof(ParallelPool) + n * sizeof(Lane);
    ParallelPool *pool = worker_map(s, bytes);
    if (!pool) return failure(s, E_MEMORY);
    pool->bytes = bytes;
    pool->capacity = (unsigned)n;
    s->stop_parallel = stop;
    s->parallel = pool;
    return OK;
}

static int prepare(State *s, unsigned workers, size_t stack, bool pin) {
    ParallelPool *pool = s->parallel;
    stack = (stack + STACK_GRANULE - 1) & ~(size_t)(STACK_GRANULE - 1);
    uint64_t cpus[THREAD_CORES / 64];
    unsigned core = 0;
    size_t bits = 0;
    if (pin) {
        long bytes = linux_call(204, 0, sizeof(cpus), (long)(uintptr_t)cpus, 0, 0, 0);
        if (bytes <= 0 || bytes > (long)sizeof(cpus)) return failure(s, E_DENIED);
        bits = (size_t)bytes * 8;
    }
    for (unsigned i = 0; i < workers; ++i) {
        Lane *lane = pool->lanes + i;
        uint64_t selected = UINT64_C(1) << 32;
        if (pin) {
            while (core < bits && !(cpus[core / 64] & (UINT64_C(1) << (core % 64)))) ++core;
            if (core == bits) return failure(s, E_DENIED);
            selected = core++;
        }
        if (lane->stack >= stack && (!pin || lane->core == selected)) continue;
        if (lane->stack && retire(s, lane)) return (int)s->tag;
        ThreadOptions options = {.core = selected};
        uint64_t input = (uintptr_t)lane;
        uint64_t layout = (uint64_t)stack << 32 | TASK_WORDS | 1;
        if (s->spawn(s, &lane->handle, &input, (ThreadEntry){.word = parallel_worker}, layout, &options))
            return (int)s->tag;
        lane->core = pin ? (unsigned)selected : UINT32_MAX;
        lane->stack = stack;
        if (pool->active <= i) pool->active = i + 1;
    }
    return OK;
}

static uint64_t divide_up(uint64_t n, uint64_t divisor) {
    return (n - 1) / divisor + 1;
}

static unsigned dispatch(ParallelPool *pool, Job *job, unsigned workers, uint64_t begin, uint64_t end) {
    uint64_t length = end - begin;
    if (length < workers) workers = (unsigned)length;
    uint64_t width = length / workers;
    unsigned extra = (unsigned)(length % workers);
    for (unsigned i = 0; i < workers; ++i) {
        Lane *lane = pool->lanes + i;
        lane->job = job;
        lane->begin = begin;
        begin += width + (i < extra);
        lane->end = job->adaptive ? end : begin;
        signal_lane(&lane->command, RUN);
    }
    for (unsigned i = 0; i < workers; ++i) await_change(&pool->lanes[i].command, RUN);
    return workers;
}

static int collect(State *s, ParallelPool *pool, unsigned workers, Type type, Operator op, uint64_t *sum) {
    Lane *failed = NULL;
    bool overflow = false;
    for (unsigned i = 0; i < workers; ++i) {
        Lane *lane = pool->lanes + i;
        if (sum && !failed && !overflow) {
            uint64_t end = lane->failed < lane->end ? lane->failed : lane->end;
            for (uint64_t j = lane->begin; j < end; ++j) {
                if (calculate(type, op, *sum, lane->results[j - lane->begin], sum) != VALID) {
                    overflow = true;
                    break;
                }
            }
        }
        if (lane->failed == UINT64_MAX) continue;
        if (!overflow && (!failed || lane->failed < failed->failed)) {
            if (failed) release_reason_payload(&failed->diagnostic.reason);
            failed = lane;
        } else release_reason_payload(&lane->diagnostic.reason);
    }
    if (overflow) return failure(s, P_OVERFLOW);
    if (!failed) return OK;
    Diagnostic cause = failed->diagnostic;
    s->line = cause.line;
    s->tag = cause.tag;
    s->problem = cause.problem;
    replace_reason_payload(&s->reason, cause.reason);
    return (int)s->tag;
}

static uint64_t partition(Job *job, uint64_t address, uint64_t plan, unsigned capacity) {
    unsigned flags = parallel_flags(plan);
    uint64_t grain = parallel_grain(plan);
    uint64_t alignment = 1;
    if (job->type & LIST) {
        uint64_t bytes = flags & PAR_FIRST_TOUCH ? STACK_GRANULE : PAR_ALIGNMENT;
        uint64_t width = element_bytes(element(job->type));
        alignment = bytes / width;
        job->bias = (address / width + job->first) % alignment;
    }
    if (!grain) grain = PAR_DEFAULT_GRAIN;
    if (job->adaptive) {
        uint64_t target = divide_up(job->length, (uint64_t)capacity * 8);
        grain = target < alignment ? alignment : target;
    } else if (!(flags & (PAR_REDUCE | PAR_DETERMINISTIC))) {
        uint64_t even = divide_up(job->length + job->bias, capacity);
        if (even > grain) grain = even;
    }
    job->span = divide_up(grain, alignment) * alignment;
    return divide_up(job->length + job->bias, job->span);
}

static int dispatch_job(State *s, ParallelPool *pool, Job *job, uint64_t address, size_t stack,
                        uint64_t plan, uint64_t *sum) {
    unsigned flags = parallel_flags(plan);
    job->chunks = partition(job, address, plan, pool->capacity);
    unsigned workers = job->chunks < pool->capacity ? (unsigned)job->chunks : pool->capacity;
    if (prepare(s, workers, stack, (flags & PAR_FIRST_TOUCH) != 0)) return (int)s->tag;
    Operator op = (plan >> 24) & 255;
    for (uint64_t start = 0; start < job->chunks;) {
        uint64_t count = job->chunks - start;
        if (sum && count > workers * BATCH) count = workers * BATCH;
        unsigned used = dispatch(pool, job, workers, start, start + count);
        if (collect(s, pool, used, job->type, op, sum)) return (int)s->tag;
        start += count;
    }
    return OK;
}

int rt_thread_parallel(State *s, Value *dst, Value *args, Entry fn, uint64_t layout, uint64_t plan) {
    if (!s->spawn || !s->join || s->region || s->request || s->authority) return failure(s, E_DENIED);
    unsigned flags = parallel_flags(plan);
    Type type = plan & 255, counter = (plan >> 8) & 255;
    bool reduce = flags & PAR_REDUCE;
    unsigned inputs = (unsigned)layout;
    size_t stack = layout >> 32;
    if (!integer(counter) || inputs < 2 || inputs > PAR_ARGUMENTS - (type != 0) || !stack || stack > MAX_STACK ||
        (type && !(integer(list_leaf(type)) || floating(list_leaf(type)) || unqualified(list_leaf(type)) == BOOL)) ||
        (type && list_depth(type) > 1) ||
        (reduce && (!(integer(type) || floating(type)) || ((plan >> 24) & 255) != ADD || (flags & PAR_ADAPTIVE))) ||
        (!reduce && type && !(type & LIST))) return failure(s, E_DENIED);
    uint64_t first = args[0].bits, last = args[1].bits;
    int order = compare_numbers(counter, first, last);
    bool exclusive = flags & PAR_EXCLUSIVE;
    if (order > 0 || (!order && exclusive)) return OK;
    uint64_t length = last - first + !exclusive;
    if (!length || length > INT64_MAX) return failure(s, P_OVERFLOW);
    if (!s->parallel && make_pool(s)) return (int)s->tag;
    ParallelPool *pool = s->parallel;
    ValueJob values = {.job = {.execute = execute_values, .first = first, .length = length,
                              .type = type, .inputs = inputs, .adaptive = (flags & PAR_ADAPTIVE) != 0},
                       .kernel = fn, .args = args};
    if (type & LIST) {
        if (unique(s, dst, 0, type)) return (int)s->tag;
        values.output = *dst;
        values.output.owner = NULL;
    }
    uint64_t sum = reduce ? dst->bits : 0;
    int status = dispatch_job(s, pool, &values.job, type & LIST ? dst->bits : 0, stack, plan, reduce ? &sum : NULL);
    if (!status && reduce) replace(dst, number(sum));
    return status;
}

static inline __attribute__((always_inline)) int parallel_words(State *s, uint64_t *dst,
                    const uint64_t *args, WordEntry fn, uint64_t layout, uint64_t plan, bool output) {
    if (!s->spawn || !s->join || s->region || s->request || s->authority) return failure(s, E_DENIED);
    unsigned flags = parallel_flags(plan);
    Type type = plan & 255, counter = (plan >> 8) & 255;
    bool reduce = flags & PAR_REDUCE;
    unsigned inputs = (unsigned)layout;
    size_t stack = layout >> 32;
    if (!integer(counter) || !parallel_word_packet_inputs(inputs, output ? 2 : (unsigned)reduce) || !stack || stack > MAX_STACK ||
        (output ? (reduce || !(type & LIST) || !dst || (dst[1] && !dst[0]) || list_depth(type) != 1 ||
                    !(integer(element(type)) || floating(element(type)) || unqualified(element(type)) == BOOL)) :
                  (reduce ? (!dst || !(integer(type) || floating(type)) || ((plan >> 24) & 255) != ADD ||
                             (flags & PAR_ADAPTIVE)) : type != 0))) return failure(s, E_DENIED);
    uint64_t first = args[0], last = args[1];
    int order = compare_numbers(counter, first, last);
    bool exclusive = flags & PAR_EXCLUSIVE;
    if (order > 0 || (!order && exclusive)) return OK;
    uint64_t length = last - first + !exclusive;
    if (!length || length > INT64_MAX) return failure(s, P_OVERFLOW);
    if (!s->parallel && make_pool(s)) return (int)s->tag;
    WordJob words = {.job = {.execute = output ? execute_output_words : execute_words, .first = first, .length = length,
                            .type = type, .inputs = inputs, .adaptive = (flags & PAR_ADAPTIVE) != 0},
                    .kernel = fn, .args = args, .output = output ? dst : NULL};
    uint64_t sum = !output && reduce ? *dst : 0;
    int status = dispatch_job(s, s->parallel, &words.job, output ? dst[0] : 0, stack, plan, !output && reduce ? &sum : NULL);
    if (!output && !status && reduce) *dst = sum;
    return status;
}


int rt_thread_parallel_words(State *s, uint64_t *dst, const uint64_t *args, WordEntry fn,
                             uint64_t layout, uint64_t plan) {
    return parallel_words(s, dst, args, fn, layout, plan, false);
}

int rt_thread_parallel_output_words(State *s, uint64_t *dst, const uint64_t *args, WordEntry fn,
                                    uint64_t layout, uint64_t plan) {
    return parallel_words(s, dst, args, fn, layout, plan, true);
}

#endif
