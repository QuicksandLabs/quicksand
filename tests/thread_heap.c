#include "pages.h"
#include "local_snapshot.h"
#include "swiss.h"
#include "thread_span_layout.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>

void rt_catch(State *, Value *);

enum { WORKERS = 8, BLOCKS = 32768, COPIES = 20000 };

typedef struct {
    State local;
    Value *blocks, list, table, result;
    unsigned offset;
    atomic_uint *ready;
    atomic_bool *start;
} Job;

static Value buffer(State *s, size_t length) {
    Value v = {0};
    assert(!allocate_value(s, &v, length, U8 | LIST));
    v.length = (int64_t)length;
    return v;
}

static void *worker(void *arg) {
    Job *job = arg;
    State *s = &job->local;
    atomic_fetch_add(job->ready, 1);
    while (!atomic_load(job->start)) sched_yield();
    Value table = retain(job->table);
    Value key = number(7), own = number(job->offset + 1);
    Type type = table_layout(I32, I32, false);
    assert(!rt_table_put(s, &table, &key, &own, type, rt_probe16));
    assert(table.owner != job->table.owner);
    for (unsigned i = job->offset; i < BLOCKS; i += WORKERS) {
        Value block = job->blocks[i];
        assert(data(block)[block.length - 1] == (unsigned char)i);
        release(block);
        Value local = buffer(s, 1 + i % 1021);
        data(local)[0] = (unsigned char)i;
        release(local);
    }
    for (unsigned i = 0; i < COPIES; ++i) {
        Value list = retain(job->list);
        assert(list.length == 2);
        Value child = retain(*item(list, i % 2));
        assert(data(child)[0] == (unsigned char)(i % 2));
        if (i % 97 == 0) {
            assert(!rt_append(s, &list, &child, NULL, LIST | U8 | LIST_LEVEL));
            assert(list.owner != job->list.owner && list.length == 3);
        }
        release(child);
        release(list);
    }
    assert(!rt_table_get(s, &job->result, &table, &key, LOOKUP_VALUE, rt_probe8));
    assert(job->result.bits == own.bits);
    release(table);
    job->result = buffer(s, job->offset % 2 ? 24 : 3 * PAGE_SIZE + job->offset);
    data(job->result)[0] = (unsigned char)job->offset;
    return NULL;
}

static void concurrent_release(void) {
    State root = {.limit = MAX_HEAP};
    Value *blocks = calloc(BLOCKS, sizeof(*blocks));
    assert(blocks);
    Value table = {0}, key = number(7), first = number(100), rows = {0};
    assert(!rt_table_put(&root, &table, &key, &first, table_layout(I32, I32, false), rt_probe16));
    for (unsigned j = 0; j < 2; ++j) {
        Value child = buffer(&root, j ? 3 * PAGE_SIZE : 33);
        data(child)[0] = (unsigned char)j;
        assert(!rt_append(&root, &rows, &child, NULL, LIST | U8 | LIST_LEVEL));
        release(child);
    }
    assert(publish_value(rows) && publish_value(table));
    assert(!exclusive_owner(rows.owner) && !exclusive_owner(item(rows, 1)->owner));
    for (unsigned i = 0; i < BLOCKS; ++i) {
        size_t bytes = i % 1024 == 0 ? 2 * PAGE_SIZE : 1 + ((i * 353u) & 1023u);
        blocks[i] = buffer(&root, bytes);
        data(blocks[i])[bytes - 1] = (unsigned char)i;
        assert(publish_value(blocks[i]));
    }
    atomic_uint ready = 0;
    atomic_bool start = false;
    Job jobs[WORKERS];
    pthread_t workers[WORKERS];
    for (unsigned k = 0; k < WORKERS; ++k) {
        jobs[k] = (Job){.local = {.root = &root, .limit = MAX_HEAP}, .blocks = blocks,
                        .list = rows, .table = table, .offset = k, .ready = &ready, .start = &start};
        assert(!pthread_create(&workers[k], NULL, worker, &jobs[k]));
    }
    while (atomic_load(&ready) < WORKERS) sched_yield();
    atomic_store(&start, true);
    for (unsigned i = 0; i < BLOCKS; ++i) {
        Value local = buffer(&root, 1 + ((i * 419u) & 1023u));
        if (i % 31 == 0) drain_heap(&root);
        release(local);
    }
    for (unsigned k = 0; k < WORKERS; ++k) {
        assert(!pthread_join(workers[k], NULL));
        assert(adopt_heap(&root, &jobs[k].local));
        assert(!jobs[k].local.heap && !jobs[k].local.mapped);
        assert(data(jobs[k].result)[0] == k);
        release(jobs[k].result);
    }
    Value check = {0};
    assert(!rt_table_get(&root, &check, &table, &key, LOOKUP_VALUE, rt_probe16));
    assert(check.bits == first.bits);
    release(table);
    release(rows);
    free(blocks);
    drain_heap(&root);
    assert(!root.heap && !root.direct);
    shutdown_heap(&root);
    assert(!root.mapped && !root.team_mapped);
}


static void handoff(void) {
    State root = {.limit = MAX_HEAP};
    State child = {.root = &root, .limit = MAX_HEAP};
    State other = {.limit = MAX_HEAP};
    assert(!adopt_heap(&other, &child));
    assert(!adopt_heap(&child, &child));
    Value small = buffer(&child, 11);
    root.limit = 0;
    assert(!adopt_heap(&root, &child));
    assert(page_of(small.owner)->owner == &child && !root.heap && child.heap);
    root.limit = MAX_HEAP;
    assert(adopt_heap(&root, &child));
    assert(page_of(small.owner)->owner == &root);
    release(small);
    size_t mapped = root.mapped;
    for (int i = 0; i < 256; ++i) {
        Value a = buffer(&child, 5);
        Value b = buffer(&child, 6);
        assert(adopt_heap(&root, &child));
        release(a);
        release(b);
        assert(root.mapped == mapped && !root.heap && !child.owned);
    }
    for (int i = 0; i < 8; ++i) {
        Allocation *first = acquire(&child, PAGE_SIZE);
        Allocation *middle = acquire(&child, PAGE_SIZE);
        Allocation *last = acquire(&child, PAGE_SIZE);
        assert(first && middle && last);
        middle->data[29] = 178;
        assert(!grow_direct(&root, middle, 8 * PAGE_SIZE));
        middle = grow_direct(&child, middle, 4 * PAGE_SIZE);
        assert(middle && middle->data[29] == 178);
        assert(direct_header(first)->prev == direct_header(middle));
        assert(direct_header(last)->next == direct_header(middle));
        assert(adopt_heap(&root, &child));
        assert(root.direct == direct_header(first) && !child.direct);
        assert(direct_header(last)->prev == direct_header(middle));
        assert(direct_header(first)->next == direct_header(middle));
        assert(!grow_direct(&child, middle, 8 * PAGE_SIZE));
        middle = grow_direct(&root, middle, 8 * PAGE_SIZE);
        assert(middle && middle->data[29] == 178);
        reclaim(middle);
        reclaim(first);
        reclaim(last);
        assert(!root.heap && !root.direct && root.team_mapped == mapped);
    }
    Frame frame = {0};
    root.frame = &frame;
    Duty node = {0};
    assert(!rt_enter_region(&root, &node, 32768, SCOPE_ARENA));
    Value region = buffer(&root, 13);
    assert(!publish_value(region) && exclusive_owner(region.owner));
    assert(adopt_heap(&root, &child));
    release(region);
    rt_exit_scope(&root, &node);
    assert(!root.heap);
    root.limit = block_bytes(7);
    for (unsigned i = 0; i < 10000; ++i) {
        Value local = buffer(&root, 7);
        assert(publish_value(local));
        release(local);
    }
    drain_heap(&root);
    assert(!root.heap);
    shutdown_heap(&root);
    assert(!root.mapped && !root.team_mapped);
}

/* A compiler-shaped entry consumes the staging owner by address after
 * frame entry. Prefix and suffix words bracket the original launch
 * pair, exercising normalization at a non-terminal argument position. */
static int take_span_worker(State *s, uint64_t *out, const uint64_t *args) {
    if (!args[0]) return failure(s, E_MEMORY); // frame entry did not take
    PackedList *stage = (PackedList *)(uintptr_t)args[1];
    PackedList owner = {0};
    rt_move_unique_packed(&owner, stage);
    if (owner.length) {
        uint32_t first;
        memcpy(&first, owner.allocation->data, sizeof(first));
        first += (uint32_t)(args[0] + args[2]);
        memcpy(owner.allocation->data, &first, sizeof(first));
    }
    rt_move_unique_packed((PackedList *)(void *)out, &owner);
    return OK;
}

#ifndef QS_ASAN
static int take_subrange_worker(State *s, uint64_t *out, const uint64_t *args) {
    PackedList *stage = (PackedList *)(uintptr_t)args[1];
    PackedList owner = {0}, range = {0};
    rt_move_unique_packed(&owner, stage);
    Allocation *original = owner.allocation;
    int64_t bounds[] = {1,3};
    assert(!rt_take_unique_range(s, &range, &owner, bounds, LIST | U32));
    assert(!owner.allocation && range.allocation == original && range.length == 2);
    rt_move_unique_packed((PackedList *)(void *)out, &range);
    return OK;
}
#endif

static void taken_thread_span(void) {
    State root = {.limit = MAX_HEAP};
    uint32_t data[] = {10, 20, 30};
    uint64_t args[] = {2, (uintptr_t)data, 3, 7};
    ThreadResultEntry descriptor = {.entry = take_span_worker, .transfer = rt_thread_transfer_unique_list};
    ThreadEntry entry = {.typed = &descriptor};
    uint64_t layout = (UINT64_C(256) * 1024 << 32) | TASK_WORDS | TASK_STATE |
                      (2u << 16) | thread_span_launch_layout(4, 1, 4);
    uint64_t handle = 0;
    root.limit = 0;
    assert(rt_thread_start_taken_span_words(&root, &handle, args, entry, layout, NULL) == ERROR);
    assert(root.problem == E_MEMORY && !handle && !root.heap && !root.thread_bytes);
    rt_catch(&root, NULL);
    root.limit = MAX_HEAP;
#ifndef QS_ASAN
    // Linux raw clone uses its own stack, outside ASan's pthread stack
    // instrumentation. Generated-language tests cover that launch ABI;
    // the normal C team test also exercises adoption and discard.
    PackedList result = {0};
    assert(!rt_thread_start_taken_span_words(&root, &handle, args, entry, layout, NULL));
    data[0] = 1000;
    assert(!rt_thread_join_typed_words(&root, &result, &handle));
    uint32_t first;
    memcpy(&first, result.allocation->data, sizeof(first));
    assert(first == 19 && result.length == 3 && !handle && !root.thread_bytes);
    rt_drop_unique_packed(&result);
    assert(!root.heap);
    args[0] = 0;
    assert(!rt_thread_start_taken_span_words(&root, &handle, args, entry, layout, NULL));
    assert(rt_thread_join_typed_words(&root, &result, &handle) == ERROR);
    assert(root.problem == E_MEMORY && !result.allocation && !root.heap && !root.thread_bytes);
    rt_catch(&root, NULL);
    args[0] = 2;
    assert(!rt_thread_start_taken_span_words(&root, &handle, args, entry, layout, NULL));
    root.limit = 0;
    assert(rt_thread_join_typed_words(&root, &result, &handle) == ERROR);
    assert(root.problem == E_MEMORY && !result.allocation && !root.heap && !root.thread_bytes);
    rt_catch(&root, NULL);
    root.limit = MAX_HEAP;
    assert(!rt_thread_start_taken_span_words(&root, &handle, args, entry, layout, NULL));
    assert(!rt_thread_join_typed_words(&root, NULL, &handle));
    assert(!root.heap && !root.thread_bytes);
    // Join a nonzero-origin range of the very allocation moved out of
    // the child. Its adopted payload must remain writable and growable,
    // and the subsequent parent drop must reclaim it exactly once.
    descriptor.entry = take_subrange_worker;
    size_t stable_mapped = 0, stable_team = 0;
    for (unsigned j = 0; j < 32; ++j) {
        assert(!rt_thread_start_taken_span_words(&root, &handle, args, entry, layout, NULL));
        assert(!rt_thread_join_typed_words(&root, &result, &handle));
        assert(result.length == 2 && result.allocation && root.heap && !root.thread_bytes);
        uint32_t cells[3] = {0};
        memcpy(cells, result.allocation->data, 2 * sizeof(uint32_t));
        assert(cells[0] == 20 && cells[1] == 30);
        assert(!rt_push_unique_packed(&root, &result, 99, LIST | U32));
        memcpy(cells, result.allocation->data, sizeof(cells));
        assert(result.length == 3 && cells[0] == 20 && cells[1] == 30 && cells[2] == 99);
        rt_drop_unique_packed(&result);
        assert(!root.heap && !root.thread_bytes);
        if (!j) { stable_mapped = root.mapped; stable_team = root.team_mapped; }
        else assert(root.mapped == stable_mapped && root.team_mapped == stable_team);
    }
#endif
    shutdown_heap(&root);
    assert(!root.mapped && !root.team_mapped);
}

void parallel_tests(void);

void thread_heap_tests(void) {
    parallel_tests();
    handoff();
    taken_thread_span();
    concurrent_release();
}
