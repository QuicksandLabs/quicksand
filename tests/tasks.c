#include "runtime.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>

void rt_catch(State *s, Value *dst);

enum { VALUE_TASK = (1u << 16) | 1, TOTAL = 16001 };
static atomic_uint calls;

static int product(State *s, Value *out, Value *args) {
    assert(s->tasks && s->stack >= TASK_RESERVE);
    *out = number(args->bits * args->bits);
    atomic_fetch_add_explicit(&calls, 1, memory_order_relaxed);
    return OK;
}

static int nested(State *s, Value *out, Value *args) {
    if (!args->bits) {
        *out = number(7);
        return OK;
    }
    Value a = number(args->bits - 1), b = number(args->bits), child = {0}, second = {0};
    if (rt_task_spawn(s, &child, &a, nested, VALUE_TASK)) return (int)s->tag;
    if (rt_task_spawn(s, &second, &b, product, VALUE_TASK)) return (int)s->tag;
    Value other = {0};
    if (rt_task_await(s, &other, &second)) return (int)s->tag;
    if (rt_task_await(s, out, &child)) return (int)s->tag;
    out->bits += other.bits;
    return OK;
}

static int make_list(State *s, Value *out, Value *args) {
    Value list = {0};
    if (allocate_value(s, &list, 128, LIST | U32)) return ERROR;
    for (unsigned j = 0; j < 128; ++j) {
        Value item = number(args->bits + j);
        assert(!rt_append(s, &list, &item, NULL, LIST | U32));
    }
    out[0] = list;
    out[1] = retain(args[1]);
    return OK;
}

static int broken(State *s, Value *out, Value *args) {
    (void)out;
    s->line = (unsigned)args->bits;
    return failure(s, P_ZERO);
}

static void check_jobs(State *s) {
    Value *handles = calloc(TOTAL, sizeof(*handles));
    assert(handles);
    atomic_store(&calls, 0);
    for (unsigned i = 0; i < TOTAL; ++i) {
        Value arg = number(i);
        assert(!rt_task_spawn(s, handles + i, &arg, product, VALUE_TASK));
    }
    for (unsigned i = 0; i < TOTAL; ++i) {
        unsigned index = i * 997 % TOTAL;
        Value out = {0};
        assert(!rt_task_await(s, &out, handles + index));
        assert(out.bits == index * index && !handles[index].bits);
    }
    assert(atomic_load(&calls) == TOTAL);
    free(handles);
    Value child = {0}, input = number(12), result = {0};
    assert(!rt_task_spawn(s, &child, &input, nested, VALUE_TASK));
    assert(!rt_task_await(s, &result, &child));
    assert(result.bits == 657);
}

static void check_values(State *s) {
    enum { COUNT = 600 };
    Value handles[COUNT] = {0}, args[2] = {0};
    assert(!allocate_value(s, args + 1, 8193, LIST | U64));
    Value item = number(712);
    assert(!rt_append(s, args + 1, &item, NULL, LIST | U64));
    for (unsigned i = 0; i < COUNT; ++i) {
        args[0] = number(i);
        assert(!rt_task_spawn(s, handles + i, args, make_list, TASK_STATE | (2u << 16) | 2));
    }
    release(args[1]);
    for (unsigned i = COUNT; i; --i) {
        Value result[2] = {0};
        assert(!rt_task_await(s, result, handles + i - 1));
        assert(result[0].length == 128 && result[1].length == 1);
        for (unsigned j = 0; j < 128; ++j) assert(list_value(result[0], j, U32).bits == i - 1 + j);
        assert(list_value(result[1], 0, U64).bits == 712);
        release(result[0]);
        release(result[1]);
    }
}

void task_tests(State *s, unsigned workers) {
    Frame frame = {.stack_limit = MAX_STACK};
    s->frame = &frame;
    Value handle = {0}, count = number(workers), node = {0}, zero = number(0);
    assert(rt_scheduler_open(s, &handle, &zero, &node, MAX_STACK) == ERROR);
    assert(s->problem == E_DENIED && !s->tasks);
    rt_catch(s, NULL);
    assert(!rt_scheduler_open(s, &handle, &count, &node, MAX_STACK));
    assert(frame.duties && s->tasks);
    check_jobs(s);
    check_values(s);
    Value inner = {0}, entry = {0}, child = {0}, n = number(91), one = number(1);
    assert(!rt_task_spawn(s, &child, &n, broken, VALUE_TASK));
    assert(!rt_scheduler_open(s, &inner, &one, &entry, MAX_STACK));
    assert(rt_task_await(s, NULL, &child) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close(s, &inner, &entry));
    assert(rt_task_await(s, NULL, &child) == PANIC);
    assert(s->problem == P_ZERO && s->line == 91);
    rt_catch(s, NULL);
    if (workers == 1) {
        s->stack = MAX_STACK - TASK_RESERVE + 1;
        assert(!rt_task_spawn(s, &child, &n, product, VALUE_TASK));
        assert(rt_task_await(s, NULL, &child) == PANIC);
        assert(s->problem == P_STACK);
        rt_catch(s, NULL);
        s->stack = 0;
    }
    atomic_store(&calls, 0);
    for (unsigned i = 0; i < 401; ++i)
        assert(!rt_task_spawn(s, &child, &n, i == 42 ? broken : product, VALUE_TASK));
    assert(rt_scheduler_close(s, &handle, &node) == PANIC && !frame.duties && !s->tasks);
    assert(atomic_load(&calls) == 400 && s->problem == P_ZERO && s->line == 91);
    rt_catch(s, NULL);
    drain_heap(s);
    assert(!s->heap && !s->stack);
    s->frame = NULL;
}
