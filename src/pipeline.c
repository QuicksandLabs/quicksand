#define _GNU_SOURCE
#include "pipeline.h"
#include "incremental.h"
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    _Alignas(64) atomic_uint next;
    atomic_uint node;
    unsigned end;
    Pool *pool;
    pthread_t thread;
} Worker;

struct Pool {
    pthread_mutex_t lock;
    pthread_cond_t ready, done;
    Worker *workers;
    unsigned generation, threads, running, inferred;
    bool closing;
    Program *program;
    Instance **items;
    Task task;
    IndexTask indexed;
    unsigned batch;
    atomic_uint failed;
    Token location;
    char message[4096];
};

uint64_t nanos(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) fatal("cannot read monotonic clock");
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

unsigned available_jobs(void) {
    cpu_set_t mask;
    long cpus = sched_getaffinity(0, sizeof(mask), &mask) ? sysconf(_SC_NPROCESSORS_ONLN) : CPU_COUNT(&mask);
    return cpus < 1 ? 1 : cpus > 32 ? 32 : (unsigned)cpus;
}

static bool execute(Pool *pool, unsigned index, Failure *failure) {
    Failure *saved = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(saved);
        return false;
    }
    if (pool->indexed) pool->indexed(pool->program, index);
    else pool->task(pool->program, pool->items[index]);
    catch_errors(saved);
    return true;
}

static void drain(Pool *pool, Worker *queue, Failure *failure) {
    for (;;) {
        if (atomic_load_explicit(&queue->next, memory_order_relaxed) >= queue->end) return;
        unsigned start = atomic_fetch_add_explicit(&queue->next, pool->batch, memory_order_relaxed);
        if (start >= queue->end) return;
        unsigned end = start + pool->batch;
        if (end > queue->end) end = queue->end;
        for (unsigned n = start; n < end; ++n) {
            if (n >= atomic_load_explicit(&pool->failed, memory_order_relaxed)) return;
            if (execute(pool, n, failure)) continue;
            pthread_mutex_lock(&pool->lock);
            if (n < atomic_load_explicit(&pool->failed, memory_order_relaxed)) {
                atomic_store_explicit(&pool->failed, n, memory_order_relaxed);
                pool->location = failure->location;
                memcpy(pool->message, failure->message, strlen(failure->message) + 1);
            }
            pthread_mutex_unlock(&pool->lock);
            return;
        }
    }
}

static void consume(Worker *self) {
    Pool *pool = self->pool;
    Failure failure;
    unsigned node;
    if (getcpu(NULL, &node)) node = UINT_MAX;
    atomic_store_explicit(&self->node, node, memory_order_relaxed);
    drain(pool, self, &failure);
    bool remote = false;
    unsigned id = (unsigned)(self - pool->workers);
    for (unsigned n = 1; n <= pool->threads; ++n) {
        Worker *other = pool->workers + ((id + n) % (pool->threads + 1));
        if (atomic_load_explicit(&other->node, memory_order_relaxed) == node) drain(pool, other, &failure);
        else remote = true;
    }
    if (remote) {
        for (unsigned n = 0; n <= pool->threads; ++n) drain(pool, pool->workers + n, &failure);
    }
}

static void *worker(void *arg) {
    Worker *self = arg;
    Pool *pool = self->pool;
    unsigned generation = 0;
    pthread_mutex_lock(&pool->lock);
    for (;;) {
        while (!pool->closing && pool->generation == generation) pthread_cond_wait(&pool->ready, &pool->lock);
        if (pool->closing) break;
        generation = pool->generation;
        pthread_mutex_unlock(&pool->lock);
        consume(self);
        pthread_mutex_lock(&pool->lock);
        if (!--pool->running) pthread_cond_signal(&pool->done);
    }
    pthread_mutex_unlock(&pool->lock);
    return NULL;
}

static Pool *start(Program *p, unsigned tasks) {
    Pool *pool = allocate(sizeof(Pool));
    pool->program = p;
    unsigned count = p->jobs < tasks ? p->jobs : tasks;
    size_t mask = _Alignof(Worker) - 1;
    uintptr_t raw = (uintptr_t)allocate(count * sizeof(Worker) + mask);
    pool->workers = (Worker *)((raw + mask) & ~mask);
    atomic_init(&pool->failed, tasks);
    if (pthread_mutex_init(&pool->lock, NULL)) return NULL;
    if (pthread_cond_init(&pool->ready, NULL)) {
        pthread_mutex_destroy(&pool->lock);
        return NULL;
    }
    if (pthread_cond_init(&pool->done, NULL)) {
        pthread_cond_destroy(&pool->ready);
        pthread_mutex_destroy(&pool->lock);
        return NULL;
    }
    for (unsigned i = 0; i < count; ++i) {
        Worker *w = pool->workers + i;
        atomic_init(&w->node, UINT_MAX);
        atomic_init(&w->next, 0);
        w->pool = pool;
        if (!i) continue;
        if (pthread_create(&w->thread, NULL, worker, w)) break;
        ++pool->threads;
    }
    return pool;
}

static void distribute(Program *p, unsigned count, Task task, Instance **items, IndexTask indexed, unsigned capacity) {
    if (!p->pool && p->jobs > 1 && capacity > 1) p->pool = start(p, capacity);
    Pool *pool = p->pool;
    if (!pool || capacity < 2) {
        if (indexed) {
            for (unsigned j = 0; j < count; ++j) indexed(p, j);
        } else {
            for (unsigned j = 0; j < count; ++j) task(p, items[j]);
        }
        return;
    }
    pthread_mutex_lock(&pool->lock);
    atomic_store_explicit(&pool->failed, count, memory_order_relaxed);
    pool->task = task;
    pool->items = items;
    pool->indexed = indexed;
    pool->running = pool->threads;
    unsigned total = pool->threads + 1;
    unsigned batch = count / (total * 16);
    pool->batch = batch < 1 ? 1 : batch > 32 ? 32 : batch;
    unsigned first = 0;
    for (unsigned i = 0; i < total; ++i) {
        Worker *w = pool->workers + i;
        atomic_store_explicit(&w->next, first, memory_order_relaxed);
        first += count / total + (i < count % total);
        w->end = first;
    }
    ++pool->generation;
    pthread_cond_broadcast(&pool->ready);
    pthread_mutex_unlock(&pool->lock);
    consume(pool->workers);
    pthread_mutex_lock(&pool->lock);
    while (pool->running) pthread_cond_wait(&pool->done, &pool->lock);
    pthread_mutex_unlock(&pool->lock);
    if (atomic_load_explicit(&pool->failed, memory_order_relaxed) < count)
        error(pool->location.source ? &pool->location : NULL, "%s", pool->message);
}

void parallel(Program *p, Task task) {
    if (!p->ordered) {
        p->ordered = allocate(sizeof(Instance *) * (size_t)p->instance_count);
        int n = 0;
        for (Instance *i = p->instances; i; i = i->next) p->ordered[n++] = i;
    }
    unsigned count = (unsigned)p->instance_count;
    distribute(p, count, task, p->ordered, NULL, count < 32 ? 1 : count);
}

void parallel_inference(Program *p, Instance **items, unsigned count, Task task) {
    distribute(p, count, task, items, NULL, count);
    if (p->pool && p->pool->threads) p->pool->inferred += count;
}

void parallel_indices(Program *p, unsigned count, IndexTask task) {
    distribute(p, count, NULL, NULL, task, count < 32 ? 1 : count);
}

void parallel_files(Program *p, unsigned count, unsigned capacity, IndexTask task) {
    if (capacity > count) capacity = count;
    bool temporary = !p->pool && capacity < p->jobs;
    distribute(p, count, NULL, NULL, task, capacity);
    if (temporary) finish_pool(p);
}

void finish_pool(Program *p) {
    Pool *pool = p->pool;
    if (!pool) return;
    pthread_mutex_lock(&pool->lock);
    pool->closing = true;
    pthread_cond_broadcast(&pool->ready);
    pthread_mutex_unlock(&pool->lock);
    for (unsigned i = 1; i <= pool->threads; ++i)
        if (pthread_join(pool->workers[i].thread, NULL)) fatal("cannot join compiler worker");
    pthread_cond_destroy(&pool->done);
    pthread_cond_destroy(&pool->ready);
    pthread_mutex_destroy(&pool->lock);
    p->pool = NULL;
}

void report_times(Program *p) {
    if (!p->timings) return;
    if (p->cache_hit) {
        fprintf(stderr, "cache hit   modules %d   total %.3f ms\n", p->module_count, 1e-6 * (nanos() - p->start_ns));
        return;
    }
    unsigned layouts = 0;
    for (Instance *i = p->instances; i; i = i->next)
        if (i->reuse && i->reuse->restored_layout) ++layouts;
    fprintf(stderr, "cache %s   reused syntax %u   checked %u   encoded %u   register layouts %u\n",
            p->cache ? "miss" : "off", p->parsed_hits, p->checked_hits, p->encoded_hits, layouts);
    double ms = 1e-6;
    fprintf(stderr, "parse %.3f ms   analyze %.3f ms   encode/link %.3f ms   total %.3f ms\n",
            ms * p->parsing_ns, ms * p->analysis_ns, ms * p->encoding_ns, ms * (nanos() - p->start_ns));
    fprintf(stderr, "modules %d   instances %d   workers %u   reserved %zu KiB   parallel inference %u\n",
            p->module_count, p->instance_count, p->pool ? p->pool->threads + 1 : 1,
            (memory_reserved() + 1023) / 1024, p->pool ? p->pool->inferred : 0);
    for (Instance *i = p->instances; i; i = i->next) {
        Token *t = i->function->name;
        fprintf(stderr, "%s:%u %s   infer %.3f ms   check %.3f ms   encode %.3f ms\n",
                t->source->path, t->line, t->text, ms * i->inference_ns, ms * i->checking_ns, ms * i->encoding_ns);
    }
}
