#include "runtime.h"
#include "parallel.h"
#include "task_layout.h"
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

void rt_catch(State *s, Value *dst);
void task_tests(State *s, unsigned workers);

typedef struct {
    State child;
    WordEntry entry;
    uint64_t arg;
    pthread_t thread;
} TestThread;

static unsigned started, joined, limit;

static void *run(void *arg) {
    TestThread *worker = arg;
    assert(!worker->entry(&worker->child, NULL, &worker->arg));
    return NULL;
}

static int spawn(State *s, uint64_t *handle, const void *args, ThreadEntry entry, uint64_t layout, const ThreadOptions *options) {
    (void)options;
    assert((unsigned)layout == (TASK_WORDS | 1));
    if (started == limit) return failure(s, E_DENIED);
    TestThread *worker = calloc(1, sizeof(*worker));
    assert(worker);
    worker->arg = *(const uint64_t *)args;
    worker->entry = entry.word;
    worker->child.root = heap_root(s);
    worker->child.limit = MAX_HEAP;
    worker->child.stack_limit = layout >> 32;
    assert(!pthread_create(&worker->thread, NULL, run, worker));
    *handle = (uintptr_t)worker;
    ++started;
    return OK;
}

static int join(State *s, void *result, uint64_t *handle) {
    assert(!result);
    TestThread *worker = (TestThread *)(uintptr_t)*handle;
    assert(!pthread_join(worker->thread, NULL));
    assert(!worker->child.stack && !worker->child.tag);
    assert(adopt_heap(s, &worker->child));
    free(worker);
    *handle = 0;
    ++joined;
    return OK;
}

static int map_values(State *s, Value *out, Value *args) {
    (void)out;
    unsigned first = (unsigned)args[0].bits;
    unsigned last = (unsigned)args[1].bits;
    Value list = args[4];
    unsigned *words = (unsigned *)(void *)data(list);
    if (last >= list.length) return failure(s, P_INDEX);
    assert(!list.owner && list.stride == 4 && first <= last);
    assert(first == args[2].bits || (uintptr_t)(words + first) % args[3].bits == 0);
    for (unsigned j = first; j <= last; ++j) ++words[j];
    return OK;
}

static int add(State *s, Value *out, Value *args) {
    (void)s;
    int64_t result = 0;
    for (int64_t j = signed_bits(args[0].bits); j <= signed_bits(args[1].bits); ++j) result += j;
    *out = number((uint64_t)result);
    return OK;
}

static int fail(State *s, Value *out, Value *args) {
    (void)out;
    s->line = (unsigned)args[0].bits;
    return failure(s, P_ASSERT);
}

static int fail_later(State *s, Value *out, Value *args) {
    return args[0].bits == 1 ? add(s, out, args) : fail(s, out, args);
}

static int invoke(State *s, Entry kernel, Value *output, Value *input, unsigned count, uint64_t plan) {
    return rt_thread_parallel(s, output, input, kernel, ((uint64_t)16384 << 32) | count, plan);
}

static void writes(State *s) {
    enum { COUNT = 38013 };
    Value list = {0};
    Type type = LIST | U32;
    assert(!allocate_value(s, &list, COUNT, type));
    list.length = COUNT;
    memset(data(list), 0, COUNT * 4);
    Value alias = retain(list);
    Value args[] = {number(3), number(COUNT - 5), number(3), number(64)};
    for (unsigned n = 0; n < 17; ++n) {
        unsigned flags = n % 2 ? PAR_ADAPTIVE : PAR_DETERMINISTIC;
        if (n == 16 && s->parallelism == 1) {
            flags = PAR_FIRST_TOUCH;
            args[3] = number(4096);
        }
        uint64_t plan = parallel_plan(type, I32, flags, ADD, n * 27 + 7);
        assert(!invoke(s, map_values, &list, args, 4, plan));
        assert(list.owner != alias.owner);
        for (unsigned i = 0; i < COUNT; ++i) {
            assert(!list_value(alias, i, U32).bits);
            assert(list_value(list, i, U32).bits == (i >= 3 && i <= COUNT - 5 ? n + 1 : 0));
        }
    }
    args[1] = number(COUNT);
    assert(invoke(s, map_values, &list, args, 4, parallel_plan(type, I32, 0, ADD, 4096)) == PANIC);
    assert(s->problem == P_INDEX);
    rt_catch(s, NULL);
    args[0] = number(COUNT);
    assert(!invoke(s, map_values, &list, args, 4, parallel_plan(type, I32, PAR_EXCLUSIVE, ADD, 1)));
    release(alias);
    release(list);
}

static void reductions(State *s) {
    uint64_t plan = parallel_plan(I64, I64, PAR_REDUCE | PAR_DETERMINISTIC, ADD, 7);
    Value args[] = {number((uint64_t)-5000), number(5001)};
    Value sum = number(39);
    assert(!invoke(s, add, &sum, args, 2, plan));
    assert(sum.bits == 5040);
    args[0] = number(27);
    assert(invoke(s, fail, &sum, args, 2, plan) == PANIC);
    assert(s->problem == P_ASSERT && s->line == 27 && sum.bits == 5040);
    rt_catch(s, NULL);
    sum = number(INT32_MAX);
    args[0] = args[1] = number(1);
    plan = parallel_plan(I32, I32, PAR_REDUCE, ADD, 4096);
    assert(invoke(s, add, &sum, args, 2, plan) == PANIC);
    assert(s->problem == P_OVERFLOW && sum.bits == INT32_MAX);
    rt_catch(s, NULL);
    args[1] = number(20);
    plan = parallel_plan(I32, I32, PAR_REDUCE | PAR_DETERMINISTIC, ADD, 1);
    s->line = 91;
    assert(invoke(s, fail_later, &sum, args, 2, plan) == PANIC);
    assert(s->problem == P_OVERFLOW && s->line == 91 && sum.bits == INT32_MAX);
    rt_catch(s, NULL);
    sum = number(1);
    assert(invoke(s, fail_later, &sum, args, 2, plan) == PANIC);
    assert(s->problem == P_ASSERT && s->line == 2 && sum.bits == 1);
    rt_catch(s, NULL);
    args[1] = number(1);
    assert(!invoke(s, add, &sum, args, 2, plan));
    assert(sum.bits == 2);
}

static void lazy_storage(void) {
    State s = {.limit = MAX_HEAP};
    size_t size = 6 * STACK_GRANULE;
    unsigned char *buffer = aligned_alloc(STACK_GRANULE, size);
    assert(buffer);
    size_t strides[] = {ALLOCATION_ALIGNMENT, STACK_GRANULE - ALLOCATION_ALIGNMENT, STACK_GRANULE};
    for (unsigned i = 0; i < sizeof(strides) / sizeof(*strides); ++i) {
        unsigned char *base = buffer + strides[i];
        unsigned char *data_start = base + ALLOCATION_ALIGNMENT;
        for (size_t count = 2 * STACK_GRANULE - 1; count < 3 * STACK_GRANULE + 5; count += 257) {
            memset(buffer, 0xa5, size);
            memset(base, 0, ALLOCATION_ALIGNMENT);
            Value value = {0};
            uint64_t info = (count << 32) | (ARRAY_ZERO << 8) | PACK_LAZY | LIST | U8;
            assert(!rt_array(&s, &value, NULL, base, info, NULL));
            assert(value.length == (int64_t)count && data(value) == data_start);
            for (size_t j = 0; j < strides[i]; ++j) assert(buffer[j] == 0xa5);
            for (size_t j = 0; j < count; ++j) assert(data_start[j] == 0);
            for (unsigned char *p = data_start + count; p < buffer + size; ++p) assert(*p == 0xa5);
            release(value);
        }
    }
    free(buffer);
}

void parallel_tests(void) {
    lazy_storage();
    for (unsigned workers = 1; workers <= 8; workers += workers == 3 ? 5 : 1) {
        State s = {.limit = MAX_HEAP, .spawn = spawn, .join = join, .parallelism = workers};
        started = joined = 0;
        limit = workers - 1;
        Value sum = number(20);
        Value args[] = {number(1), number(20000)};
        uint64_t plan = parallel_plan(I64, I32, PAR_REDUCE, ADD, 173);
        assert(invoke(&s, add, &sum, args, 2, plan) == ERROR);
        assert(s.problem == E_DENIED && sum.bits == 20 && started == workers - 1);
        rt_catch(&s, NULL);
        limit = 100;
        assert(!invoke(&s, add, &sum, args, 2, plan));
        assert(sum.bits == 200010020 && started == workers);
        reductions(&s);
        assert(started == workers && !joined);
        writes(&s);
        assert(s.thread_bytes && s.parallel);
        s.stop_parallel(&s);
        // Expanded native outcome scheduler matrix opens more pools.
        // The intentional spawn-failure cap belongs to the separate
        // tests above and below, not this successful stress workload.
        limit=1000;
        task_tests(&s, workers);
        if (workers == 3) {
            Frame frame = {.stack_limit = MAX_STACK};
            s.frame = &frame;
            limit = started + 1;
            Duty node = {0};
            assert(rt_scheduler_open(&s, &node, workers, MAX_STACK) == ERROR);
            assert(s.problem == E_DENIED && !node.payload && !node.next && !s.tasks && !frame.duties);
            rt_catch(&s, NULL);
            s.frame = NULL;
        }
        shutdown_heap(&s);
        assert(!s.thread_bytes && !s.parallel && !s.heap && !s.mapped && !s.team_mapped);
        assert(started == joined);
    }
}
