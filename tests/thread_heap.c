#include "pages.h"
#include "swiss.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <pthread.h>
#include <sched.h>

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
    Value node = {0}, scope = {0}, size = number(32768);
    assert(!rt_enter_scope(&root, &node, &size, &scope, SCOPE_ARENA));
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

void parallel_tests(void);

void thread_heap_tests(void) {
    parallel_tests();
    handoff();
    concurrent_release();
}
