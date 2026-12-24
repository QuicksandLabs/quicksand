#include "pages.h"
#include <assert.h>
#include <stdio.h>
#include <sys/syscall.h>
#ifdef QS_THREADS
#include <pthread.h>
#endif

static _Thread_local struct {
    unsigned home, policy, bound, segments, huge, releases;
    bool denied, reject_payload, bad_query, no_nodes;
} calls;

long __real_linux_call(long id, long a, long b, long c, long d, long e, long f);

long __wrap_linux_call(long id, long a, long b, long c, long d, long e, long f) {
    if (id == SYS_getcpu) {
        assert(!a && b && !c && !d && !e && !f);
        if (calls.bad_query) return -38;
        *(unsigned *)(uintptr_t)b = calls.home;
        return 0;
    }
    if (id == SYS_get_mempolicy) {
        assert(!a && b && c == NUMA_NODES + 1 && !d && e == 4 && !f);
        if (calls.no_nodes) return -1;
        uint64_t *mask = (uint64_t *)(uintptr_t)b;
        mask[0] = 3;
        mask[1] = 64;
        return 0;
    }
    if (id == SYS_mbind) {
        assert(a && !(a % 4096) && b > 0 && !(b % 4096) && d && e == NUMA_NODES + 1 && !f);
        const uint64_t *mask = (const uint64_t *)(uintptr_t)d;
        if (c == 2) {
            unsigned count = 0;
            for (unsigned i = 0; i < NUMA_NODES / 64; ++i) {
                if (!mask[i]) continue;
                assert(!(mask[i] & (mask[i] - 1)));
                calls.policy = NUMA_BIND + i * 64 + (unsigned)__builtin_ctzll(mask[i]);
                ++count;
            }
            assert(count == 1);
        } else {
            assert(c == 3 && mask[0] == 3 && mask[1] == 64);
            for (unsigned i = 2; i < NUMA_NODES / 64; ++i) assert(!mask[i]);
            calls.policy = NUMA_INTERLEAVE;
        }
        if (calls.denied || (b > 4096 && calls.reject_payload)) return -1;
        ++calls.bound;
        if (b == SEGMENT_BYTES) ++calls.segments;
        return 0;
    }
    if (id == SYS_madvise && c == 14) ++calls.huge;
    if (id == SYS_madvise && c == 8) ++calls.releases;
    return __real_linux_call(id, a, b, c, d, e, f);
}

static Value take(State *s, size_t bytes, unsigned policy) {
    Value value = {.owner = acquire(s, bytes)};
    assert(value.owner);
    if (direct_block(value.owner)) assert(calls.policy == policy);
    else assert(page_origin(s, page_of(value.owner))->policy == policy);
    value.owner->data[0] = 0x57;
    value.owner->data[bytes - 1] = 0x5a;
    return value;
}

static void enter(State *s, Value node[2], unsigned policy) {
    Value arg = number(policy >= NUMA_BIND ? policy - NUMA_BIND : 0);
    unsigned kind = policy == NUMA_INTERLEAVE ? SCOPE_INTERLEAVE : SCOPE_NODE;
    assert(!rt_numa_enter(s, node, &arg, node + 1, kind));
    assert(current_cache(s)->policy == policy);
}

static void finish(State *s) {
    assert(!s->heap && !s->placement && !s->frame->duties);
    shutdown_heap(s);
    assert(!s->mapped && !s->pages.next && !s->pages.pool);
#ifdef QS_THREADS
    assert(!s->team_mapped && !s->direct);
#endif
}

static void policies(void) {
    Frame frame = {0};
    State s = {.limit = MAX_HEAP, .frame = &frame};
    Value outer[2] = {0}, inner[2] = {0};
    calls.home = 2;
    Value local = take(&s, 120, NUMA_BIND + 2);
    assert(calls.bound == 2 && calls.segments == 1 && calls.huge == 1);
    enter(&s, outer, NUMA_BIND + 70);
    Value node = take(&s, 120, NUMA_BIND + 70);
    Value big = take(&s, 3u << 20, NUMA_BIND + 70);
    assert(calls.huge == 3);
    Allocation *grown = grow_direct(&s, big.owner, 4u << 20);
    assert(grown && grown->data[0] == 0x57 && grown->data[(3u << 20) - 1] == 0x5a);
    big.owner = grown;
    enter(&s, inner, NUMA_INTERLEAVE);
    Value spread = take(&s, 120, NUMA_INTERLEAVE);
    Value large = take(&s, 40000, NUMA_INTERLEAVE);
    release(node);
    release(local);
    rt_exit_scope(&s, inner);
    unsigned before = calls.bound;
    node = take(&s, 120, NUMA_BIND + 70);
    assert(calls.bound == before);
    rt_exit_scope(&s, outer);
    assert(!s.placement);
    release(spread);
    release(node);
    release(large);
    release(big);
    enter(&s, outer, NUMA_BIND + NUMA_NODES - 1);
    assert(calls.policy == NUMA_BIND + NUMA_NODES - 1);
    enter(&s, inner, NUMA_INTERLEAVE);
    Value checkpoint = {0};
    rt_unwind(&s, &checkpoint);
    assert(!s.placement);
    finish(&s);
}

static void denied(void) {
    Frame frame = {0};
    State s = {.limit = MAX_HEAP, .frame = &frame};
    Value scopes[2] = {0}, bad = number(NUMA_NODES), zero = number(0);
    assert(rt_numa_enter(&s, scopes, &bad, scopes + 1, SCOPE_NODE) == ERROR);
    assert(s.problem == E_DENIED && !s.mapped);
    calls.no_nodes = true;
    assert(rt_numa_enter(&s, scopes, &zero, scopes + 1, SCOPE_INTERLEAVE) == ERROR);
    assert(s.problem == E_DENIED && !s.mapped);
    calls.no_nodes = false;
    calls.denied = true;
    assert(rt_numa_enter(&s, scopes, &zero, scopes + 1, SCOPE_NODE) == ERROR);
    assert(s.problem == E_DENIED && !s.mapped && !s.pages.next);
    release(take(&s, 30, NUMA_LOCAL));
    assert(s.pages.local_only);
    calls.denied = false;
    enter(&s, scopes, NUMA_BIND);
    size_t prior = s.mapped;
    calls.reject_payload = true;
    assert(!acquire(&s, 40) && s.mapped == prior);
    assert(!acquire(&s, 80000) && s.mapped == prior);
    calls.reject_payload = false;
    release(take(&s, 40, NUMA_BIND));
    rt_exit_scope(&s, scopes);
    finish(&s);
    calls.bad_query = true;
    assert(local_policy() == NUMA_LOCAL);
    calls.bad_query = false;
}

static void delay_release(void) {
    Frame frame = {0};
    State s = {.limit = MAX_HEAP, .frame = &frame};
    Value blocks[20];
    unsigned start = calls.releases;
    for (unsigned j = 0; j < 20; ++j) blocks[j] = take(&s, 30000, NUMA_BIND + calls.home);
    for (unsigned j = 0; j < 20; ++j) release(blocks[j]);
    assert(calls.releases - start == 8);
    size_t bytes = s.mapped;
    for (unsigned j = 0; j < 100; ++j) release(take(&s, 30000, NUMA_BIND + calls.home));
    assert(s.mapped == bytes && calls.releases - start == 8);
    finish(&s);
}

#ifdef QS_THREADS

typedef struct {
    State state;
    Frame frame;
    unsigned home;
    Value live, direct;
} Job;

static void *parallel(void *input) {
    Job *job = input;
    State *s = &job->state;
    calls.home = job->home;
    s->frame = &job->frame;
    Value binding[2] = {0};
    job->live = take(s, 140, NUMA_BIND + calls.home);
    job->direct = take(s, 40000, NUMA_BIND + calls.home);
    enter(s, binding, NUMA_INTERLEAVE);
    for (unsigned i = 0; i < 3000; ++i) release(take(s, 140, NUMA_INTERLEAVE));
    rt_exit_scope(s, binding);
    return NULL;
}

static void handoff(void) {
    enum { THREADS = 16 };
    Frame frame = {0};
    State s = {.limit = MAX_HEAP, .frame = &frame};
    Job jobs[THREADS];
    pthread_t threads[THREADS];
    for (unsigned i = 0; i < THREADS; ++i) {
        jobs[i] = (Job){.home = i % 4, .state = {.limit = MAX_HEAP, .root = &s}};
        assert(!pthread_create(&threads[i], NULL, parallel, jobs + i));
    }
    Value node[2] = {0};
    for (unsigned i = 0; i < 100; ++i) {
        enter(&s, node, NUMA_BIND + i % 4);
        release(take(&s, 140, NUMA_BIND + i % 4));
        rt_exit_scope(&s, node);
    }
    for (unsigned i = 0; i < THREADS; ++i) {
        assert(!pthread_join(threads[i], NULL));
        Job *job = &jobs[i];
        assert(adopt_heap(&s, &job->state));
        assert(!job->state.mapped && !job->state.pages.next);
        Page *page = page_of(job->live.owner);
        assert(page->cache->policy == NUMA_BIND + job->home);
        assert(page->cache == page_origin(&s, page));
        assert(job->live.owner->data[139] == 0x5a && job->direct.owner->data[39999] == 0x5a);
        release(job->live);
        release(job->direct);
    }
    for (PageCache *c = &s.pages; c; c = c->next)
        for (Page *page = c->pool; page; page = page->next)
            assert(page_origin(&s, page) == c && !page->owner && !page->cache && !page->live);
    finish(&s);
}

static void nested(void) {
    Frame frame = {0};
    State root = {.limit = MAX_HEAP, .frame = &frame};
    State parent = {.limit = MAX_HEAP, .root = &root};
    State child = {.limit = MAX_HEAP, .root = &root};
    calls.home = 3;
    Value a = take(&child, 100, NUMA_BIND + 3);
    Value b = take(&child, 100, NUMA_BIND + 3);
    assert(adopt_heap(&parent, &child));
    assert(!page_of(a.owner)->cache);
    release(a);
    release(b);
    assert(!parent.owned);
    calls.home = 4;
    Value last = take(&child, 44, NUMA_BIND + 4);
    assert(adopt_heap(&parent, &child));
    assert(adopt_heap(&root, &parent));
    assert(page_of(last.owner)->cache->policy == NUMA_BIND + 4);
    release(last);
    finish(&root);
}
#endif

static int task_location(State *s, Value *out, Value *args) {
    unsigned policy = (unsigned)args->bits;
    assert(current_cache(s)->policy == policy);
    Value value = take(s, 91, policy ? policy : NUMA_BIND + calls.home);
    release(value);
    *out = number(policy);
    return OK;
}

static void scheduled_placement(void) {
    Frame frame = {.stack_limit = MAX_STACK};
    State s = {.limit = MAX_HEAP, .frame = &frame};
    Value local = number(1), scheduler[2] = {0}, node[2] = {0}, out = {0};
    uint64_t first = 0, second = 0;
    Value a = number(NUMA_LOCAL), b = number(NUMA_BIND + 70);
    calls.home = 2;
    assert(!rt_scheduler_open(&s, scheduler, &local, scheduler + 1, 0));
    assert(!rt_task_spawn_managed_raw(&s, &first, &a, task_location, 1 | (1u << 16)));
    enter(&s, node, (unsigned)b.bits);
    assert(!rt_task_spawn_managed_raw(&s, &second, &b, task_location, 1 | (1u << 16)));
    assert(!rt_task_await_managed_raw(&s, &out, &first));
    assert(!out.bits && current_cache(&s)->policy == b.bits);
    rt_exit_scope(&s, node);
    enter(&s, node, NUMA_INTERLEAVE);
    assert(!rt_task_await_managed_raw(&s, &out, &second));
    assert(out.bits == b.bits && current_cache(&s)->policy == NUMA_INTERLEAVE);
    rt_exit_scope(&s, node);
    assert(!rt_scheduler_close(&s, scheduler, scheduler + 1));
    finish(&s);
}

int main(void) {
    policies();
    denied();
    delay_release();
    scheduled_placement();
#ifdef QS_THREADS
    handoff();
    nested();
#endif
    puts("NUMA placement, fallback and page ownership passed");
    return 0;
}
