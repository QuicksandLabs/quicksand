#include "runtime.h"
#include "pages.h"
#include "task_layout.h"
#include "task_reason.h"
#include "outcome_entry.h"
#include "nested_list_api.h"
#include "nested_list_cells.h"
#include "header_list_api.h"
#include "header_list_cells.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sched.h>
#include <time.h>

void rt_catch(State *s, Value *dst);
int rt_reserve(State *, size_t, Frame *, const Limits *);
int rt_leave_empty(State *);
void native_outcome_task_matrix(State *, unsigned, Duty *);
int rt_fail(State *s, Value *unused, Value *reason, Value *other, unsigned problem);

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
    Value a = number(args->bits - 1), b = number(args->bits);
    uint64_t child = 0, second = 0;
    if (rt_task_spawn_managed_raw(s, &child, &a, nested, VALUE_TASK)) return (int)s->tag;
    if (rt_task_spawn_managed_raw(s, &second, &b, product, VALUE_TASK)) return (int)s->tag;
    Value other = {0};
    if (rt_task_await_managed_raw(s, &other, &second)) return (int)s->tag;
    if (rt_task_await_managed_raw(s, out, &child)) return (int)s->tag;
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
    uint64_t *handles = calloc(TOTAL, sizeof(*handles));
    assert(handles);
    atomic_store(&calls, 0);
    for (unsigned i = 0; i < TOTAL; ++i) {
        Value arg = number(i);
        assert(!rt_task_spawn_managed_raw(s, handles + i, &arg, product, VALUE_TASK));
    }
    for (unsigned i = 0; i < TOTAL; ++i) {
        unsigned index = i * 997 % TOTAL;
        Value out = {0};
        assert(!rt_task_await_managed_raw(s, &out, handles + index));
        assert(out.bits == index * index && !handles[index]);
    }
    assert(atomic_load(&calls) == TOTAL);
    free(handles);
    uint64_t child = 0;
    Value input = number(12), result = {0};
    assert(!rt_task_spawn_managed_raw(s, &child, &input, nested, VALUE_TASK));
    assert(!rt_task_await_managed_raw(s, &result, &child));
    assert(result.bits == 657);
}

static int word_pair(State *s, uint64_t *out, const uint64_t *args) {
    assert(s->tasks && s->stack >= TASK_RESERVE);
    *out = args[0] + args[1];
    return OK;
}

static int word_void(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    assert(s->tasks && s->stack >= TASK_RESERVE && args[0] == 7);
    return OK;
}

static int word_product(State *s, uint64_t *out, const uint64_t *args) {
    assert(s->tasks && s->stack >= TASK_RESERVE);
    out[0] = args[0] + args[1];
    out[1] = args[0] * args[1];
    out[2] = args[0];
    return OK;
}

static int value_product(State *s, Value *out, Value *args) {
    assert(s->tasks && s->stack >= TASK_RESERVE);
    out[0] = number(args[0].bits + args[1].bits);
    out[1] = number(args[0].bits * args[1].bits);
    out[2] = args[0];
    return OK;
}

static int value_pair(State *s, Value *out, Value *args) {
    assert(s->tasks && s->stack >= TASK_RESERVE);
    *out = number(args[0].bits + args[1].bits);
    return OK;
}

static int word_broken(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    s->line = (unsigned)*args;
    return failure(s, P_ZERO);
}

static atomic_uint remote_entered, remote_release;
static State *remote_origin;

static int remote_word(State *s, uint64_t *out, const uint64_t *args) {
    assert(s != remote_origin);
    atomic_store_explicit(&remote_entered, 1, memory_order_release);
    while (!atomic_load_explicit(&remote_release, memory_order_acquire)) {}
    return word_pair(s, out, args);
}

static void check_remote_word(State *s, bool word_only) {
    uint64_t handle = 0;
    uint64_t input[2] = {31, 11};
    remote_origin = s;
    atomic_store(&remote_entered, 0);
    atomic_store(&remote_release, 0);
    assert(!(word_only ? rt_task_spawn_words_raw : rt_task_spawn_word_raw)(s, &handle, input,
                                                                remote_word, (1u << 16) | 2));
    struct timespec begin, now;
    assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
    while (!atomic_load_explicit(&remote_entered, memory_order_acquire)) {
        assert(!clock_gettime(CLOCK_MONOTONIC, &now));
        assert(now.tv_sec - begin.tv_sec < 10);
        sched_yield();
    }
    input[0] = input[1] = 0;
    atomic_store_explicit(&remote_release, 1, memory_order_release);
    TaskWord result = (word_only ? rt_task_await_words_raw : rt_task_await_word_raw)(s, &handle);
    assert(!result.status && result.bits == 42 && !handle);
}

static int remote_budget_word(State *s, uint64_t *out, const uint64_t *args) {
    assert(s != remote_origin && s->budget);
    Frame frame = {.parent = s->frame};
    s->frame = &frame;
    Duty node = {0};
    WorkBudget meta = {0};
    uint64_t credit = 100;
    assert(!rt_enter_fuel(s, &node, &credit, &meta));
    assert(!rt_charge_work(s));
    atomic_store_explicit(&remote_entered, 1, memory_order_release);
    while (!atomic_load_explicit(&remote_release, memory_order_acquire)) {}
    assert(!rt_charge_work(s));
    rt_exit_scope(s, &node);
    assert(credit == 98 && !frame.duties && !meta.parent && !meta.credit && !meta.initial && !meta.remaining);
    s->frame = frame.parent;
    return word_pair(s, out, args);
}

static int charged_word(State *s, uint64_t *out, const uint64_t *args) {
    if (rt_charge_work(s)) return ERROR;
    return word_pair(s, out, args);
}

static void check_shared_work_budget(State *s) {
    Duty node = {0};
    WorkBudget meta = {0};
    uint64_t credit = 3;
    uint64_t handle = 0;
    uint64_t input[] = {31,11};
    remote_origin = s;
    atomic_store(&remote_entered, 0);
    atomic_store(&remote_release, 0);
    assert(!rt_enter_fuel(s, &node, &credit, &meta));
    assert(!rt_task_spawn_word_raw(s, &handle, input, remote_budget_word, (1u << 16) | 2));
    struct timespec begin, now;
    assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
    while (!atomic_load_explicit(&remote_entered, memory_order_acquire)) {
        assert(!clock_gettime(CLOCK_MONOTONIC, &now));
        assert(now.tv_sec - begin.tv_sec < 10);
        sched_yield();
    }
    // Parent and remote lane both debit the same balance. A worker's
    // independently declared inner cap cannot manufacture extra credit.
    assert(!rt_charge_work(s));
    atomic_store_explicit(&remote_release, 1, memory_order_release);
    TaskWord result = rt_task_await_word_raw(s, &handle);
    assert(!result.status && result.bits == 42 && !handle);
    assert(rt_charge_work(s) == ERROR && s->problem == E_BUDGET);
    rt_catch(s, NULL);
    rt_exit_scope(s, &node);
    assert(!credit && !s->budget);

    // The lexical budget may end inside an outer scheduler. Its tasks
    // must finish borrowing it before the scope record is reclaimed.
    credit = 1;
    assert(!rt_enter_fuel(s, &node, &credit, &meta));
    assert(!rt_task_spawn_word_raw(s, &handle, input, charged_word, (1u << 16) | 2));
    rt_exit_scope(s, &node);
    assert(!s->budget && !credit && handle);
    result = rt_task_await_word_raw(s, &handle);
    assert(!result.status && result.bits == 42 && !handle);
}

static int shared_heap_word(State *s, uint64_t *out, const uint64_t *args) {
    assert(s != remote_origin && s->share && s->frame && s->frame->limits);
    Allocation *held = acquire_unique(s, 40 << 10);
    assert(held);
    atomic_store_explicit(&remote_entered, 1, memory_order_release);
    while (!atomic_load_explicit(&remote_release, memory_order_acquire)) {}
    reclaim_local(held);
    return word_pair(s, out, args);
}

static void check_shared_heap_limit(State *s) {
    static const Limits limits = {64 << 10, UINT32_MAX, UINT32_MAX, 0};
    Frame frame;
    uint64_t handle = 0;
    uint64_t input[] = {31, 11};
    size_t limit = s->limit;
    remote_origin = s;
    atomic_store(&remote_entered, 0);
    atomic_store(&remote_release, 0);
    assert(!rt_reserve(s, 64, &frame, &limits));
    assert(!rt_task_spawn_word_raw(s, &handle, input, shared_heap_word, (1u << 16) | 2));
    assert(s->share && s->share->frame == &frame);
    struct timespec begin, now;
    assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
    while (!atomic_load_explicit(&remote_entered, memory_order_acquire)) {
        assert(!clock_gettime(CLOCK_MONOTONIC, &now));
        assert(now.tv_sec - begin.tv_sec < 10);
        sched_yield();
    }
    // The worker holds most of the budget, so the spawner cannot take the
    // same bytes again while that task is still running.
    assert(!acquire_unique(s, 40 << 10));
    Allocation *small = acquire_unique(s, 8 << 10);
    assert(small);
    atomic_store_explicit(&remote_release, 1, memory_order_release);
    TaskWord result = rt_task_await_word_raw(s, &handle);
    assert(!result.status && result.bits == 42 && !handle);
    Allocation *again = acquire_unique(s, 40 << 10);
    assert(again);
    reclaim_local(again);
    reclaim_local(small);
    assert(!rt_leave_empty(s));
    assert(!s->share && s->limit == limit && s->frame == frame.parent);
}

static int word_custom(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    (void)args;
    Value message = literal("task detail");
    return rt_fail(s, NULL, &message, NULL, P_CUSTOM);
}

static int word_unique_text(State *s, uint64_t *out, const uint64_t *args) {
    size_t length = *args & 127;
    unsigned char *header = NULL;
    if (!reserve_unique_whole_text(s, &header, length, 128)) return failure(s, E_MEMORY);
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    for (size_t i = 0; i < length; ++i) whole_text_chars(header)[i] = (unsigned char)('a' + i % 26);
    *out = (uintptr_t)header;
    if (*args >> 63) return failure(s, P_ZERO);
    return OK;
}

static int remote_unique_text(State *s, uint64_t *out, const uint64_t *args) {
    assert(s != remote_origin);
    int status = word_unique_text(s, out, args);
    assert(!status);
    atomic_store_explicit(&remote_entered, 1, memory_order_release);
    while (!atomic_load_explicit(&remote_release, memory_order_acquire)) {}
    return status;
}

static void check_unique_text_results(State *s, unsigned workers, Duty *node) {
    assert(!rt_scheduler_open_owned_text(s, node, workers, MAX_STACK));
    uint64_t a = 0, b = 0, input = 71;
    unsigned char *out = NULL;
    unsigned layout = VALUE_TASK | TASK_STATE;
    assert(rt_task_spawn_owned_text_raw(s, &a, &input, word_unique_text, VALUE_TASK) == ERROR);
    assert(!a && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(!rt_task_spawn_owned_text_raw(s, &a, &input, word_unique_text, layout));
    assert(!rt_task_await_unique_text_raw(s, &out, &a));
    assert(!a && whole_text_length(out) == 71);
    unsigned char *previous = out;
    input = UINT64_C(1) << 63 | 91;
    assert(!rt_task_spawn_owned_text_raw(s, &a, &input, word_unique_text, layout));
    assert(rt_task_await_unique_text_raw(s, &out, &a) == PANIC);
    assert(!a && out == previous && whole_text_length(out) == 71 && s->problem == P_ZERO);
    rt_catch(s, NULL);
    input = 112;
    assert(!rt_task_spawn_owned_text_raw(s, &b, &input, word_unique_text, layout));
    assert(!rt_task_await_unique_text_raw(s, &out, &b));
    assert(!b && whole_text_length(out) == 112);
    for (unsigned i = 0; i < 112; ++i) assert(whole_text_chars(out)[i] == (unsigned char)('a' + i % 26));
    assert(!rt_task_spawn_owned_text_raw(s, &a, &input, word_unique_text, layout));
    assert(!rt_task_await_unique_text_raw(s, NULL, &a) && !a);
    if (workers > 1) {
        remote_origin = s;
        atomic_store(&remote_entered, 0);
        atomic_store(&remote_release, 0);
        assert(!rt_task_spawn_owned_text_raw(s, &a, &input, remote_unique_text, layout));
        struct timespec begin, now;
        assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
        while (!atomic_load_explicit(&remote_entered, memory_order_acquire)) {
            assert(!clock_gettime(CLOCK_MONOTONIC, &now));
            assert(now.tv_sec - begin.tv_sec < 10);
            sched_yield();
        }
        size_t limit = s->limit;
        s->limit = s->heap;
        previous = out;
        atomic_store_explicit(&remote_release, 1, memory_order_release);
        assert(rt_task_await_unique_text_raw(s, &out, &a) == ERROR);
        assert(!a && s->problem == E_MEMORY && out == previous);
        s->limit = limit;
        rt_catch(s, NULL);
    }
    assert(!rt_task_spawn_owned_text_raw(s, &a, &input, word_unique_text, layout));
    assert(!rt_scheduler_close_owned_text(s, node));
    rt_drop_unique_whole_text(&out);
    drain_heap(s);
    assert(!out && !s->tasks && !s->heap && !s->stack);
}

static void check_mixed_unique_text_results(State *s, unsigned workers, Duty *node) {
    assert(!rt_scheduler_open_typed_drops(s, node, workers, MAX_STACK));
    uint64_t a = 0, b = 0, c = 0, args[] = {7, 9};
    Value input = number(12), boxed = {0};
    unsigned char *text = NULL;
    assert(rt_task_spawn_typed_word_raw(s, &a, args, word_unique_text, VALUE_TASK,
                                        rt_task_transfer_unique_text) == ERROR);
    assert(s->problem == E_DENIED && !a);
    rt_catch(s, NULL);
    assert(!rt_task_spawn_typed_word_raw(s, &a, args, word_unique_text, VALUE_TASK | TASK_STATE,
                                        rt_task_transfer_unique_text));
    assert(!rt_task_spawn_typed_word_raw(s, &b, args, word_pair, (1u << 16) | 2, NULL));
    assert(!rt_task_spawn_typed_mixed_raw(s, &c, &input, product, VALUE_TASK));
    TaskWord wrong = rt_task_await_typed_word_raw(s, &a);
    assert(wrong.status == ERROR && s->problem == E_DENIED && a);
    rt_catch(s, NULL);
    assert(!rt_task_await_typed_unique_text_raw(s, &text, &a));
    assert(text && whole_text_length(text) == 7 && !a);
    TaskWord scalar = rt_task_await_typed_word_raw(s, &b);
    assert(!scalar.status && scalar.bits == 16 && !b);
    assert(!rt_task_await_typed_mixed_raw(s, &boxed, &c));
    assert(!c && boxed.bits == 144);
    rt_drop_unique_whole_text(&text);
    assert(!rt_task_spawn_typed_word_raw(s, &a, args, word_unique_text, VALUE_TASK | TASK_STATE,
                                        rt_task_transfer_unique_text));
    assert(!rt_scheduler_close_typed_drops(s, node));
    drain_heap(s);
    assert(!text && !s->tasks && !s->heap && !s->stack);
}

static int word_owned_header_custom(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    (void)args;
    static const char message[] = "native owned detail";
    size_t length = sizeof(message) - 1;
    unsigned char *header = NULL;
    if (!reserve_whole_text(s, &header, length, length)) return failure(s, E_MEMORY);
    __builtin_memcpy(header, &length, TEXT_PREFIX);
    __builtin_memcpy(whole_text_chars(header), message, sizeof(message));
    int status = rt_fail_owned_header(s, header, E_CUSTOM);
    rt_drop_whole_text(&header);
    return status;
}

static int word_header_custom(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    (void)args;
    static const struct { size_t length; char text[12]; } message = {11, "task detail"};
    return rt_fail_static_header(s, (const unsigned char *)&message, P_CUSTOM);
}

static int remote_header_custom(State *s, uint64_t *out, const uint64_t *args) {
    assert(s != remote_origin);
    atomic_store_explicit(&remote_entered, 1, memory_order_release);
    while (!atomic_load_explicit(&remote_release, memory_order_acquire)) {}
    return word_header_custom(s, out, args);
}

static int remote_owned_header_custom(State *s, uint64_t *out, const uint64_t *args) {
    assert(s != remote_origin);
    atomic_store_explicit(&remote_entered, 1, memory_order_release);
    while (!atomic_load_explicit(&remote_release, memory_order_acquire)) {}
    return word_owned_header_custom(s, out, args);
}

static void check_remote_header_reason(State *s) {
    uint64_t handle = 0, input = 0;
    remote_origin = s;
    atomic_store(&remote_entered, 0);
    atomic_store(&remote_release, 0);
    assert(!rt_task_spawn_headers_raw(s, &handle, &input, remote_header_custom,
                                     VALUE_TASK | TASK_LAYOUT_REASON_HEADERS));
    struct timespec begin, now;
    assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
    while (!atomic_load_explicit(&remote_entered, memory_order_acquire)) {
        assert(!clock_gettime(CLOCK_MONOTONIC, &now));
        assert(now.tv_sec - begin.tv_sec < 10);
        sched_yield();
    }
    atomic_store_explicit(&remote_release, 1, memory_order_release);
    TaskWord result = rt_task_await_headers_raw(s, &handle);
    assert(result.status == PANIC && s->problem == P_CUSTOM && !handle);
    Value reason = {0};
    rt_catch(s, &reason);
    assert(reason.length == 11 && !reason.owner);
    for (unsigned j = 0; j < 11; ++j) assert(data(reason)[j] == (unsigned char)"task detail"[j]);
}

static void check_remote_owned_reason(State *s) {
    Value reason = {0};
    uint64_t handle = 0, input = 0;
    remote_origin = s;
    struct timespec begin, now;
    atomic_store(&remote_entered, 0);
    atomic_store(&remote_release, 0);
    size_t before = s->heap;
    assert(!rt_task_spawn_values_word_raw(s, &handle, &input, remote_owned_header_custom,
                                         VALUE_TASK | TASK_STATE | TASK_LAYOUT_REASON_VALUES));
    assert(!clock_gettime(CLOCK_MONOTONIC, &begin));
    while (!atomic_load_explicit(&remote_entered, memory_order_acquire)) {
        assert(!clock_gettime(CLOCK_MONOTONIC, &now));
        assert(now.tv_sec - begin.tv_sec < 10);
        sched_yield();
    }
    atomic_store_explicit(&remote_release, 1, memory_order_release);
    TaskWord result = rt_task_await_values_word_raw(s, &handle);
    assert(result.status == ERROR && s->problem == E_CUSTOM && !handle);
    rt_catch(s, &reason);
    assert(reason.owner && reason.length == 19);
    for (unsigned j = 0; j < 19; ++j) assert(data(reason)[j] == (unsigned char)"native owned detail"[j]);
    release(reason);
    assert(s->heap == before);
}

static int word_bad_header_custom(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    (void)args;
    static const struct { size_t length; char text[12]; } message = {11, "task detail"};
    Value reason = bytes(message.text, 10);
    return rt_fail(s, NULL, &reason, NULL, P_CUSTOM);
}

static int word_owned_custom(State *s, uint64_t *out, const uint64_t *args) {
    (void)out;
    (void)args;
    static const char message[] = "owned task detail";
    Value reason = {0};
    if (allocate_value(s, &reason, sizeof(message)-1, STR)) return ERROR;
    reason.length = sizeof(message)-1;
    for (unsigned j = 0; j < sizeof(message)-1; ++j) data(reason)[j] = (unsigned char)message[j];
    int status = rt_fail(s, NULL, &reason, NULL, E_CUSTOM);
    release(reason);
    return status;
}

static void check_compact_diagnostics(State *s, bool word_only) {
    int (*spawn)(State *, uint64_t *, const uint64_t *, WordEntry, unsigned) =
        word_only ? rt_task_spawn_words_raw : rt_task_spawn_word_raw;
    TaskWord (*await)(State *, uint64_t *) =
        word_only ? rt_task_await_words_raw : rt_task_await_word_raw;
    enum { COUNT = 513, PAIR = (1u << 16) | 2 };
    uint64_t handles[COUNT] = {0}, input[2] = {5, 8};
    size_t charged[2] = {0};
    for (unsigned pass = 0; pass < 2; ++pass) {
        drain_heap(s);
        size_t before = s->heap;
        unsigned layout = PAIR | (pass ? TASK_LAYOUT_REASON_VALUES : 0);
        for (unsigned j = 0; j < COUNT; ++j) assert(!spawn(s, handles+j, input, word_pair, layout));
        charged[pass] = s->heap - before;
        for (unsigned j = COUNT; j; --j) {
            TaskWord result = await(s, handles+j-1);
            assert(!result.status && result.bits == 13 && !handles[j-1]);
        }
    }
    assert(charged[0] < charged[1]);
    Value reason = {0};
    assert(!spawn(s, handles, input, word_custom, VALUE_TASK | TASK_LAYOUT_REASON_VALUES));
    TaskWord result = await(s, handles);
    assert(result.status == PANIC && s->problem == P_CUSTOM && !handles[0]);
    rt_catch(s, &reason);
    assert(reason.length == 11);
    for (unsigned j = 0; j < 11; ++j) assert(data(reason)[j] == (unsigned char)"task detail"[j]);
    release(reason);
    reason = (Value){0};
    assert(!spawn(s, handles, input, word_header_custom, VALUE_TASK | TASK_LAYOUT_REASON_HEADERS));
    result = await(s, handles);
    assert(result.status == PANIC && s->problem == P_CUSTOM && !handles[0]);
    rt_catch(s, &reason);
    assert(reason.length == 11 && !reason.owner);
    for (unsigned j = 0; j < 11; ++j) assert(data(reason)[j] == (unsigned char)"task detail"[j]);
    release(reason);
    reason = (Value){0};
    assert(!spawn(s, handles, input, word_bad_header_custom, VALUE_TASK | TASK_LAYOUT_REASON_HEADERS));
    result = await(s, handles);
    assert(result.status == ERROR && s->problem == E_DENIED && !handles[0]);
    rt_catch(s, NULL);
    assert(!spawn(s, handles, input, word_owned_custom, VALUE_TASK | TASK_LAYOUT_REASON_HEADERS));
    result = await(s, handles);
    assert(result.status == ERROR && s->problem == E_DENIED && !handles[0]);
    rt_catch(s, NULL);
    assert(!spawn(s, handles, input, word_custom, VALUE_TASK));
    result = await(s, handles);
    assert(result.status == ERROR && s->problem == E_DENIED && !handles[0]);
    rt_catch(s, NULL);
    assert(!spawn(s, handles, input, word_owned_custom, VALUE_TASK | TASK_STATE | TASK_LAYOUT_REASON_VALUES));
    result = await(s, handles);
    assert(result.status == ERROR && s->problem == E_CUSTOM && !handles[0]);
    rt_catch(s, &reason);
    assert(reason.length == 17);
    for (unsigned j = 0; j < 17; ++j) assert(data(reason)[j] == (unsigned char)"owned task detail"[j]);
    release(reason);
}

static void check_static_reason_transfer(State *s, bool word_only) {
    int (*spawn)(State *, uint64_t *, const uint64_t *, WordEntry, unsigned) =
        word_only ? rt_task_spawn_words_raw : rt_task_spawn_word_raw;
    TaskWord (*await)(State *, uint64_t *) =
        word_only ? rt_task_await_words_raw : rt_task_await_word_raw;
    enum { COUNT = 513 };
    uint64_t handles[COUNT] = {0}, input = 1;
    size_t charges[3] = {0};
    for (unsigned pass = 0; pass < 3; ++pass) {
        drain_heap(s);
        size_t before = s->heap;
        unsigned layout = VALUE_TASK | (pass ? TASK_LAYOUT_REASON_VALUES : TASK_LAYOUT_REASON_HEADERS) |
                          (pass == 2 ? TASK_STATE : 0);
        for (unsigned j = 0; j < COUNT; ++j) assert(!spawn(s, handles+j, &input, word_header_custom, layout));
        charges[pass] = s->heap - before;
        for (unsigned j = COUNT; j; --j) {
            TaskWord result = await(s, handles+j-1);
            assert(result.status == PANIC && s->problem == P_CUSTOM && !handles[j-1]);
            rt_catch(s, NULL);
        }
    }
    assert(charges[0] < charges[1] && charges[1] < charges[2]);
}

static void check_word_jobs(State *s) {
    enum { COUNT = 1025, PAIR = (1u << 16) | 2 };
    uint64_t handles[COUNT] = {0};
    size_t before = s->heap;
    for (unsigned j = 0; j < COUNT; ++j) {
        uint64_t input[2] = {j, 2u*j};
        assert(!rt_task_spawn_word_raw(s, &handles[j], input,
                              word_pair, PAIR | (j & 1 ? TASK_STATE : 0)));
    }
    size_t words = s->heap - before;
    for (unsigned j = COUNT; j; --j) {
        if (j & 1) {
            TaskWord result = rt_task_await_word_raw(s, &handles[j-1]);
            assert(!result.status && result.bits == 3u*(j-1) && !handles[j-1]);
        } else {
            Value result = {0};
            assert(rt_task_await_mixed_raw(s, &result, &handles[j-1]) == ERROR && s->problem == E_DENIED);
            assert(handles[j-1] && !result.bits && !result.owner);
            rt_catch(s, NULL);
            TaskWord native = rt_task_await_word_raw(s, &handles[j-1]);
            assert(!native.status && native.bits == 3u*(j-1) && !handles[j-1]);
        }
    }
    drain_heap(s);
    before = s->heap;
    for (unsigned j = 0; j < COUNT; ++j) {
        Value input[2] = {number(j), number(2u*j)};
        assert(!rt_task_spawn_mixed_raw(s, &handles[j], input, value_pair, PAIR | (j & 1 ? TASK_STATE : 0)));
    }
    size_t values = s->heap - before;
    for (unsigned j = 0; j < COUNT; ++j) {
        Value result = {0};
        assert(!rt_task_await_mixed_raw(s, &result, &handles[j]));
        assert(result.bits == 3u*j && !result.owner && !handles[j]);
    }
    assert(words < values);
    uint64_t line = 92;
    assert(!rt_task_spawn_word_raw(s, handles, &line, word_broken, VALUE_TASK));
    TaskWord failure_result = rt_task_await_word_raw(s, handles);
    assert(failure_result.status == PANIC && s->problem == P_ZERO && s->line == 92 && !handles[0]);
    rt_catch(s, NULL);
    Value inputs[2] = {number(5), number(8)}, output = {0};
    assert(!rt_task_spawn_mixed_raw(s, handles, inputs, value_pair, PAIR));
    TaskWord wrong = rt_task_await_word_raw(s, handles);
    assert(wrong.status == ERROR && s->problem == E_DENIED && handles[0]);
    rt_catch(s, NULL);
    assert(!rt_task_await_mixed_raw(s, &output, handles) && output.bits == 13 && !handles[0]);
    uint64_t guarded[3] = {UINT64_C(0x1122334455667788), 0, UINT64_C(0xfedcba9876543210)};
    uint64_t pair[2] = {5, 8};
    assert(!rt_task_spawn_word_raw(s, guarded + 1, pair, word_pair, PAIR));
    assert(guarded[0] == UINT64_C(0x1122334455667788) && guarded[1] &&
           guarded[2] == UINT64_C(0xfedcba9876543210));
    assert(!rt_task_spawn_mixed_raw(s, handles, inputs, value_pair, PAIR));
    output = (Value){0};
    assert(!rt_task_await_mixed_raw(s, &output, handles) && output.bits == 13);
    TaskWord raw = rt_task_await_word_raw(s, guarded + 1);
    assert(!raw.status && raw.bits == 13 && !guarded[1] &&
           guarded[0] == UINT64_C(0x1122334455667788) && guarded[2] == UINT64_C(0xfedcba9876543210));
    assert(!rt_task_spawn_mixed_raw(s, guarded + 1, inputs, value_pair, PAIR));
    assert(guarded[0] == UINT64_C(0x1122334455667788) && guarded[1] &&
           guarded[2] == UINT64_C(0xfedcba9876543210));
    output = (Value){0};
    assert(!rt_task_await_mixed_raw(s, &output, guarded + 1) && output.bits == 13 && !guarded[1] &&
           guarded[0] == UINT64_C(0x1122334455667788) && guarded[2] == UINT64_C(0xfedcba9876543210));
}

static void check_product_packet_memory(State *s) {
    enum { COUNT = 257, PRODUCT = (3u << 16) | 2 };
    uint64_t handles[COUNT] = {0};
    size_t charges[2];
    for (unsigned pass = 0; pass < 2; ++pass) {
        drain_heap(s);
        size_t before = s->heap;
        for (unsigned j = 0; j < COUNT; ++j) {
            if (!pass) {
                uint64_t input[] = {j, 3};
                assert(!rt_task_spawn_word_raw(s, handles + j, input, word_product, PRODUCT));
            } else {
                Value input[] = {number(j), number(3)};
                assert(!rt_task_spawn_mixed_raw(s, handles + j, input, value_product, PRODUCT));
            }
        }
        charges[pass] = s->heap - before;
        for (unsigned j = 0; j < COUNT; ++j) {
            if (!pass) {
                uint64_t out[3] = {0};
                assert(!rt_task_await_packet_raw(s, out, handles + j, 3));
                assert(out[0] == j + 3 && out[1] == j * 3 && out[2] == j);
            } else {
                Value out[3] = {0};
                assert(!rt_task_await_mixed_raw(s, out, handles + j));
                assert(out[0].bits == j + 3 && out[1].bits == j * 3 && out[2].bits == j);
            }
            assert(!handles[j]);
        }
    }
    assert(charges[0] < charges[1]);
}

static void check_values(State *s) {
    enum { COUNT = 600 };
    uint64_t handles[COUNT] = {0};
    Value args[2] = {0};
    assert(!allocate_value(s, args + 1, 8193, LIST | U64));
    Value item = number(712);
    assert(!rt_append(s, args + 1, &item, NULL, LIST | U64));
    for (unsigned i = 0; i < COUNT; ++i) {
        args[0] = number(i);
        assert(!rt_task_spawn_managed_raw(s, handles + i, args, make_list, TASK_STATE | (2u << 16) | 2));
    }
    release(args[1]);
    for (unsigned i = COUNT; i; --i) {
        Value result[2] = {0};
        assert(!rt_task_await_managed_raw(s, result, handles + i - 1));
        assert(result[0].length == 128 && result[1].length == 1);
        for (unsigned j = 0; j < 128; ++j) assert(list_value(result[0], j, U32).bits == i - 1 + j);
        assert(list_value(result[1], 0, U64).bits == 712);
        release(result[0]);
        release(result[1]);
    }
}

static NativeOutcomePair native_register_worker(State *s, uint64_t *out, const uint64_t *args,
                                                 uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)payload;
    (void)secondary;
    s->line = 100 + (unsigned)args[0];
    if (args[0] < 2) return (NativeOutcomePair){OUTCOME_ERROR_TAG + args[0], UINT64_C(0x123456789abcdef0) + args[0]};
    return (NativeOutcomePair){0, UINT32_C(0xfffffff9)};
}

static unsigned native_indirect_worker(State *s, uint64_t *out, const uint64_t *args,
                                        uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)secondary;
    s->line = 200 + (unsigned)args[0];
    uint64_t fields[2] = {args[0], UINT64_C(0xfedcba9876543210)};
    __builtin_memcpy(payload, fields, sizeof(fields));
    return OUTCOME_PANIC_TAG;
}

static unsigned native_owned_text_worker(State *s, uint64_t *out, const uint64_t *args,
                                        uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)secondary;
    unsigned char *header = NULL;
    if (rt_unique_format_whole_integer(s, &header, args[0], 0)) return s->tag;
    __builtin_memcpy(payload, &header, WHOLE_SLOT_SIZE);
    __builtin_memcpy(payload + WHOLE_SLOT_SIZE, args, WHOLE_SLOT_SIZE);
    s->line = 300 + (unsigned)args[0];
    return OUTCOME_ERROR_TAG;
}

static unsigned native_owned_list_worker(State *s, uint64_t *out, const uint64_t *args,
                                        uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)secondary;
    PackedList list = {0};
    if (rt_new_unique_packed(s, &list, LIST | I32)) return s->tag;
    if (rt_push_unique_packed(s, &list, args[0], LIST | I32) ||
        rt_push_unique_packed(s, &list, args[0] + 1, LIST | I32)) {
        rt_drop_unique_packed(&list);
        return s->tag;
    }
    __builtin_memcpy(payload, &list, sizeof(list));
    __builtin_memcpy(payload + sizeof(list), args, WHOLE_SLOT_SIZE);
    return OUTCOME_ERROR_TAG;
}

static unsigned native_list_success_worker(State *s, uint64_t *out, const uint64_t *args,
                                          uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)unused;
    (void)secondary;
    PackedList list = {0};
    if (rt_new_unique_packed(s, &list, LIST | I32)) return s->tag;
    if (rt_push_unique_packed(s, &list, args[0], LIST | I32) ||
        rt_push_unique_packed(s, &list, args[0] + 1, LIST | I32)) {
        rt_drop_unique_packed(&list);
        return s->tag;
    }
    if (args[0] & 1) {
        __builtin_memcpy(payload, &list, sizeof(list));
        __builtin_memcpy(payload + sizeof(list), args, WHOLE_SLOT_SIZE);
        return OUTCOME_ERROR_TAG;
    }
    __builtin_memcpy(out, &list, sizeof(list));
    return OUTCOME_OK_TAG;
}

static unsigned native_owned_nested_list_worker(State *s, uint64_t *out, const uint64_t *args,
                                               uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)secondary;
    PackedList outer = {0}, child = {0};
    if (rt_new_nested_list(s, &outer, 2)) return s->tag;
    for (unsigned j = 0; j < 2; ++j)
        if (rt_new_unique_packed(s, &child, LIST | I32) ||
            rt_push_unique_packed(s, &child, args[0] + 2*j, LIST | I32) ||
            rt_push_unique_packed(s, &child, args[0] + 2*j + 1, LIST | I32) ||
            rt_push_nested_list(s, &outer, &child)) {
            rt_drop_unique_packed(&child);
            rt_drop_nested_list(&outer);
            return s->tag;
        }
    __builtin_memcpy(payload, &outer, sizeof(outer));
    __builtin_memcpy(payload + sizeof(outer), args, WHOLE_SLOT_SIZE);
    return OUTCOME_ERROR_TAG;
}

static unsigned native_owned_header_list_worker(State *s, uint64_t *out, const uint64_t *args,
                                               uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)secondary;
    PackedList list = {0};
    unsigned char *header = NULL;
    if (rt_new_header_list(s, &list, 2)) return s->tag;
    for (unsigned j = 0; j < 2; ++j)
        if (rt_unique_format_whole_integer(s, &header, args[0] + j, 0) ||
            rt_push_header_list(s, &list, &header)) {
            rt_drop_unique_whole_text(&header);
            rt_drop_header_list(&list);
            return s->tag;
        }
    __builtin_memcpy(payload, &list, sizeof(list));
    __builtin_memcpy(payload + sizeof(list), args, WHOLE_SLOT_SIZE);
    return OUTCOME_ERROR_TAG;
}

static NativeOutcomePair native_nested_worker(State *s, uint64_t *out, const uint64_t *args,
                                               uint64_t unused, unsigned char *payload, const NativeDiagnosticTarget *secondary) {
    (void)out;
    (void)unused;
    (void)payload;
    (void)secondary;
    uint64_t child = 0, input = 1;
    const NativeDiagnosticPlan *plan = (const NativeDiagnosticPlan *)(uintptr_t)args[0];
    unsigned layout = VALUE_TASK | TASK_STATE | TASK_LAYOUT_REASON_VALUES;
    if (rt_task_spawn_native_outcome_raw(s, &child, &input, (uintptr_t)native_register_worker, layout, plan))
        return (NativeOutcomePair){s->tag, 0};
    return (NativeOutcomePair){0, 7};
}

static uint64_t native_reason_word(ReasonPayload reason, unsigned offset, Type nominal) {
    assert(reason.form == REASON_NATIVE);
    const NativeDiagnosticPacket *packet = native_reason_packet(reason);
    const NativeDiagnosticAlternative *item = packet->alternative;
    assert(item && item->payload_type == nominal && offset + sizeof(uint64_t) <= item->payload_bytes);
    uint64_t bits;
    __builtin_memcpy(&bits, packet->data + offset, sizeof(bits));
    return bits;
}

static void check_native_outcomes(State *s, unsigned workers, Duty *node) {
    _Alignas(NativeDiagnosticPlan) unsigned char register_bytes[sizeof(NativeDiagnosticPlan) +
        2 * sizeof(NativeDiagnosticAlternative)] = {0};
    NativeDiagnosticPlan *small = (NativeDiagnosticPlan *)(void *)register_bytes;
    *small = (NativeDiagnosticPlan){.payload_bytes = 8, .success_type = I32, .count = 2, .register_result = true,
                                   .scope_bytes = 24};
    small->alternatives[0] = (NativeDiagnosticAlternative){.tag = OUTCOME_ERROR_TAG, .payload_type = 256, .payload_bytes = 8, .plan_offset = sizeof(*small)};
    small->alternatives[1] = (NativeDiagnosticAlternative){.tag = OUTCOME_ERROR_TAG + 1, .payload_type = 257, .payload_bytes = 8, .plan_offset = sizeof(*small) + sizeof(NativeDiagnosticAlternative)};
    _Alignas(NativeDiagnosticPlan) unsigned char indirect_bytes[sizeof(NativeDiagnosticPlan) +
        sizeof(NativeDiagnosticAlternative)] = {0};
    NativeDiagnosticPlan *wide = (NativeDiagnosticPlan *)(void *)indirect_bytes;
    *wide = (NativeDiagnosticPlan){.payload_bytes = 16, .success_type = VOID, .count = 1};
    wide->alternatives[0] = (NativeDiagnosticAlternative){.tag = OUTCOME_PANIC_TAG, .payload_type = 258, .payload_bytes = 16, .plan_offset = sizeof(*wide)};
    _Alignas(8) unsigned char scope[96], primary[24], secondary[24];
    NativeDiagnosticTarget output = {primary, secondary, sizeof(primary), sizeof(secondary)};
    unsigned layout = VALUE_TASK | TASK_STATE | TASK_LAYOUT_REASON_VALUES;
    uint64_t handle = 0, result = 42;
    assert(!rt_scheduler_open_native_outcomes(s, node, workers, MAX_STACK, scope, 24));
    for (uint64_t arg = 0; arg < 3; ++arg) {
        assert(!rt_task_spawn_native_outcome_raw(s, &handle, &arg, (uintptr_t)native_register_worker, layout, small));
        int status = rt_task_await_native_outcome_raw(s, &result, &handle, &output, 1);
        assert(!handle);
        if (arg < 2) {
            assert(status == ERROR && s->line == 100 + arg && s->problem == E_CUSTOM && result == 42);
            assert(s->reason.address == primary);
            assert(native_reason_word(s->reason, 0, (Type)(256 + arg)) == UINT64_C(0x123456789abcdef0) + arg);
            rt_catch_discard(s);
        } else assert(status == OK && result == (uint64_t)(int64_t)-7);
    }
    uint64_t argument = 9;
    assert(!rt_task_spawn_native_outcome_raw(s, &handle, &argument, (uintptr_t)native_indirect_worker, layout, wide));
    assert(rt_task_await_native_outcome_raw(s, &result, &handle, &output, 1) == PANIC);
    assert(!handle && s->line == 209 && s->reason.address == primary);
    assert(native_reason_word(s->reason, 0, 258) == 9);
    assert(native_reason_word(s->reason, 8, 258) == UINT64_C(0xfedcba9876543210));
    rt_catch_discard(s);
    argument = (uintptr_t)small;
    assert(!rt_task_spawn_native_outcome_raw(s, &handle, &argument, (uintptr_t)native_nested_worker, layout, small));
    assert(rt_task_await_native_outcome_raw(s, &result, &handle, &output, 1) == ERROR);
    assert(!handle && s->line == 101 && s->reason.address == primary);
    assert(native_reason_word(s->reason, 0, 257) == UINT64_C(0x123456789abcdef1));
    rt_catch_discard(s);
    argument = 0;
    uint64_t orphan = 0;
    assert(!rt_task_spawn_native_outcome_raw(s, &orphan, &argument, (uintptr_t)native_register_worker, layout, small));
    argument = 17;
    assert(!rt_task_spawn_native_outcome_raw(s, &orphan, &argument, (uintptr_t)native_indirect_worker, layout, wide));
    argument = 1;
    assert(!rt_task_spawn_native_outcome_raw(s, &orphan, &argument, (uintptr_t)native_register_worker, layout, small));
    assert(rt_scheduler_close_native_outcomes(s, node) == PANIC);
    assert(s->line == 217 && s->secondary.tag == ERROR && s->secondary.line == 100 && s->secondary.more);
    assert(native_reason_word(s->reason, 0, 258) == 17);
    assert(native_reason_word(s->reason, 8, 258) == UINT64_C(0xfedcba9876543210));
    assert(native_reason_word(s->secondary.reason, 0, 256) == UINT64_C(0x123456789abcdef0));
    assert(s->reason.address != s->secondary.reason.address);
    rt_catch_discard(s);
    drain_heap(s);
    assert(!s->frame->duties && !s->tasks && !s->heap && !s->stack);
    _Alignas(NativeDiagnosticPlan) unsigned char owned_bytes[sizeof(NativeDiagnosticPlan) +
        sizeof(NativeDiagnosticAlternative) + 2 * sizeof(NativeDiagnosticField)] = {0};
    NativeDiagnosticPlan *owned = (NativeDiagnosticPlan *)(void *)owned_bytes;
    *owned = (NativeDiagnosticPlan){.payload_bytes = 16, .success_type = VOID, .count = 1};
    size_t fields_offset = sizeof(*owned) + sizeof(NativeDiagnosticAlternative);
    owned->alternatives[0] = (NativeDiagnosticAlternative){.tag = OUTCOME_ERROR_TAG, .payload_type = 259,
        .payload_bytes = 16, .plan_offset = sizeof(*owned), .fields_offset = (uint32_t)fields_offset, .fields = 2};
    NativeDiagnosticField *fields = (NativeDiagnosticField *)(void *)(owned_bytes + fields_offset);
    fields[0] = (NativeDiagnosticField){.type = STR, .offset = 0, .drop_kind = NATIVE_DIAGNOSTIC_DROP_TEXT};
    fields[1] = (NativeDiagnosticField){.type = U64, .offset = WHOLE_SLOT_SIZE};
    uint64_t pending[128] = {0};
    assert(!rt_scheduler_open_native_outcomes(s, node, workers, MAX_STACK, scope, 24));
    for (unsigned j = 0; j < 128; ++j) {
        uint64_t arg = j + 100;
        assert(!rt_task_spawn_native_outcome_raw(s, pending + j, &arg, (uintptr_t)native_owned_text_worker, layout, owned));
    }
    for (unsigned j = 0; j < 128; ++j) {
        assert(rt_task_await_native_outcome_raw(s, &result, pending + j, &output, 1) == ERROR);
        assert(!pending[j] && s->line == 400 + j && native_reason_word(s->reason, WHOLE_SLOT_SIZE, 259) == j + 100);
        if (j & 1u) {
            unsigned char *header = NULL;
            rt_native_outcome_take_text(s, &header, 0);
            assert(header && whole_text_length(header) == 3 &&
                   native_reason_word(s->reason, 0, 259) == 0);
            assert(header[TEXT_PREFIX] == (unsigned char)('0' + (j + 100) / 100));
            rt_drop_unique_whole_text(&header);
        } else {
            rt_release_reason_owned_native(&s->reason);
            s->reason = (ReasonPayload){0};
        }
        rt_catch_discard(s);
    }
    assert(!rt_scheduler_close_native_outcomes(s, node));
    drain_heap(s);
    assert(!s->frame->duties && !s->tasks && !s->heap && !s->stack);

    // The non-owning physical alternative can carry a dynamically
    // allocated header while its unique caller remains live. The
    // runtime destructor must not release the field when this catch
    // is discarded; only the caller's ordinary drop releases it.
    owned->physical_variant = 1;
    fields[0].drop_kind = NATIVE_DIAGNOSTIC_DROP_NONE;
    for (unsigned j = 0; j < 32; ++j) {
        unsigned char *caller = NULL;
        uint64_t scalar = j + 100;
        assert(!rt_unique_format_whole_integer(s, &caller, scalar, 0));
        _Alignas(8) unsigned char payload[16] = {0};
        __builtin_memcpy(payload, &caller, sizeof(caller));
        __builtin_memcpy(payload + WHOLE_SLOT_SIZE, &scalar, sizeof(scalar));
        assert(rt_native_outcome_publish(s, owned, OUTCOME_ERROR_TAG, payload, primary) == ERROR);
        assert(rt_native_outcome_variant(s) == 1);
        assert(native_reason_word(s->reason, 0, 259) == (uintptr_t)caller);
        size_t charge = s->heap;
        rt_release_reason_owned_native(&s->reason);
        s->reason = (ReasonPayload){0};
        rt_catch_discard(s);
        assert(s->heap == charge && caller && whole_text_length(caller) == 3);
        assert(caller[TEXT_PREFIX] == '1');
        rt_drop_unique_whole_text(&caller);
        assert(!caller);
    }
    drain_heap(s);
    assert(!s->heap && !s->stack);

    *owned = (NativeDiagnosticPlan){.payload_bytes = 24, .success_type = VOID, .count = 1};
    owned->alternatives[0] = (NativeDiagnosticAlternative){.tag = OUTCOME_ERROR_TAG, .payload_type = 260,
        .payload_bytes = 24, .plan_offset = sizeof(*owned), .fields_offset = (uint32_t)fields_offset, .fields = 2};
    fields[0] = (NativeDiagnosticField){.type = LIST | I32, .offset = 0, .drop_kind = NATIVE_DIAGNOSTIC_DROP_LIST};
    fields[1] = (NativeDiagnosticField){.type = U64, .offset = 2 * WHOLE_SLOT_SIZE};
    _Alignas(8) unsigned char list_scope[128], list_primary[32], list_secondary[32];
    NativeDiagnosticTarget list_output = {list_primary, list_secondary, sizeof(list_primary), sizeof(list_secondary)};
    fields[0].drop_kind = NATIVE_DIAGNOSTIC_DROP_NONE;
    for (unsigned j = 0; j < 32; ++j) {
        PackedList caller = {0};
        assert(!rt_new_unique_packed(s, &caller, LIST | I32));
        assert(!rt_push_unique_packed(s, &caller, j, LIST | I32));
        assert(!rt_push_unique_packed(s, &caller, j + 1, LIST | I32));
        _Alignas(8) unsigned char payload[24] = {0};
        __builtin_memcpy(payload, &caller, sizeof(caller));
        assert(rt_native_outcome_publish(s, owned, OUTCOME_ERROR_TAG, payload, list_primary) == ERROR);
        size_t charge = s->heap;
        rt_release_reason_owned_list_native(&s->reason);
        s->reason = (ReasonPayload){0};
        rt_catch_discard(s);
        int32_t values[2];
        assert(caller.allocation && caller.length == 2 && s->heap == charge);
        __builtin_memcpy(values, caller.allocation->data, sizeof(values));
        assert(values[0] == (int32_t)j && values[1] == (int32_t)(j + 1));
        rt_drop_unique_packed(&caller);
    }
    drain_heap(s);
    assert(!s->heap && !s->stack);
    fields[0].drop_kind = NATIVE_DIAGNOSTIC_DROP_LIST;
    assert(!rt_scheduler_open_native_outcomes(s, node, workers, MAX_STACK, list_scope, 32));
    for (unsigned j = 0; j < 64; ++j) {
        uint64_t arg = j + 100;
        assert(!rt_task_spawn_native_outcome_raw(s, pending + j, &arg, (uintptr_t)native_owned_list_worker, layout, owned));
    }
    for (unsigned j = 0; j < 64; ++j) {
        assert(rt_task_await_native_outcome_raw(s, &result, pending + j, &list_output, 1) == ERROR);
        assert(!pending[j] && native_reason_word(s->reason, 2 * WHOLE_SLOT_SIZE, 260) == j + 100);
        if (j & 1u) {
            PackedList value = {0};
            rt_native_outcome_take_list(s, &value, 0);
            assert(value.allocation && value.length == 2 && !native_reason_word(s->reason, 0, 260) &&
                   !native_reason_word(s->reason, WHOLE_SLOT_SIZE, 260));
            int32_t cells[2];
            __builtin_memcpy(cells, value.allocation->data, sizeof(cells));
            assert(cells[0] == (int32_t)(j + 100) && cells[1] == (int32_t)(j + 101));
            rt_drop_unique_packed(&value);
        } else {
            rt_release_reason_owned_list_native(&s->reason);
            s->reason = (ReasonPayload){0};
        }
        rt_catch_discard(s);
    }
    assert(s->tasks && s->frame->duties == node);
    owned->success_type = LIST | I32;
    owned->success_drop_kind = NATIVE_DIAGNOSTIC_DROP_LIST;
    unsigned list_layout = (2u << 16) | 1u | TASK_STATE | TASK_LAYOUT_REASON_VALUES;
    for (unsigned j = 0; j < 32; ++j) {
        uint64_t arg = j + 100;
        assert(!rt_task_spawn_native_owned_list_outcome_raw(s, &handle, &arg, (uintptr_t)native_list_success_worker, list_layout, owned));
        PackedList destination = {0};
        assert(!rt_new_unique_packed(s, &destination, LIST | I32));
        assert(!rt_push_unique_packed(s, &destination, UINT64_MAX, LIST | I32));
        Allocation *original = destination.allocation;
        int status = rt_task_await_native_outcome_raw(s, (uint64_t *)(void *)&destination, &handle, &list_output, 2);
        assert(!handle);
        if (j & 1u) {
            assert(status == ERROR && destination.allocation == original && destination.length == 1);
            PackedList failure = {0};
            rt_native_outcome_take_list(s, &failure, 0);
            assert(failure.allocation && failure.length == 2);
            int32_t values[2];
            __builtin_memcpy(values, failure.allocation->data, sizeof(values));
            assert(values[0] == (int32_t)arg && values[1] == (int32_t)(arg + 1));
            rt_drop_unique_packed(&failure);
            rt_catch_discard(s);
        } else {
            assert(status == OK && destination.allocation && destination.allocation != original && destination.length == 2);
            int32_t values[2];
            __builtin_memcpy(values, destination.allocation->data, sizeof(values));
            assert(values[0] == (int32_t)arg && values[1] == (int32_t)(arg + 1));
        }
        rt_drop_unique_packed(&destination);
    }
    uint64_t discard_arg = 200;
    assert(!rt_task_spawn_native_owned_list_outcome_raw(s, &handle, &discard_arg, (uintptr_t)native_list_success_worker, list_layout, owned));
    assert(rt_task_await_native_outcome_raw(s, NULL, &handle, &list_output, 2) == OK && !handle);
    owned->success_type = VOID;
    owned->success_drop_kind = NATIVE_DIAGNOSTIC_DROP_NONE;
    owned->alternatives[0].payload_type = 261;
    fields[0].drop_kind = NATIVE_DIAGNOSTIC_DROP_NESTED_LIST;
    for (unsigned j = 0; j < 64; ++j) {
        uint64_t arg = j + 100;
        assert(!rt_task_spawn_native_outcome_raw(s, pending + j, &arg, (uintptr_t)native_owned_nested_list_worker, layout, owned));
    }
    for (unsigned j = 0; j < 64; ++j) {
        assert(rt_task_await_native_outcome_raw(s, &result, pending + j, &list_output, 1) == ERROR);
        assert(!pending[j] && native_reason_word(s->reason, 2 * WHOLE_SLOT_SIZE, 261) == j + 100);
        if (j & 1u) {
            PackedList value = {0};
            rt_native_outcome_take_nested_list(s, &value, 0);
            assert(value.allocation && value.length == 2 && !native_reason_word(s->reason, 0, 261) &&
                   !native_reason_word(s->reason, WHOLE_SLOT_SIZE, 261));
            for (unsigned k = 0; k < 2; ++k) {
                NestedCell cell = nested_cells(value)[k];
                int32_t values[2];
                assert(cell.allocation && cell.length == 2);
                __builtin_memcpy(values, cell.allocation->data, sizeof(values));
                assert(values[0] == (int32_t)(j + 100 + 2*k) && values[1] == values[0] + 1);
            }
            rt_drop_nested_list(&value);
        } else {
            rt_release_reason_owned_nested_native(&s->reason);
            s->reason = (ReasonPayload){0};
        }
        rt_catch_discard(s);
    }
    owned->alternatives[0].payload_type = 262;
    fields[0].type = LIST | STR;
    fields[0].drop_kind = NATIVE_DIAGNOSTIC_DROP_HEADER_LIST;
    for (unsigned j = 0; j < 64; ++j) {
        uint64_t arg = j + 100;
        assert(!rt_task_spawn_native_outcome_raw(s, pending + j, &arg, (uintptr_t)native_owned_header_list_worker, layout, owned));
    }
    for (unsigned j = 0; j < 64; ++j) {
        assert(rt_task_await_native_outcome_raw(s, &result, pending + j, &list_output, 1) == ERROR);
        assert(!pending[j] && native_reason_word(s->reason, 2 * WHOLE_SLOT_SIZE, 262) == j + 100);
        if (j & 1u) {
            PackedList value = {0};
            rt_native_outcome_take_header_list(s, &value, 0);
            assert(value.allocation && value.length == 2 && !native_reason_word(s->reason, 0, 262) &&
                   !native_reason_word(s->reason, WHOLE_SLOT_SIZE, 262));
            for (unsigned k = 0; k < 2; ++k) {
                unsigned char *header = header_cell(value, k);
                unsigned v = j + 100 + k;
                assert(whole_text_length(header) == 3 &&
                       header[TEXT_PREFIX] == '0' + v / 100 &&
                       header[TEXT_PREFIX+1] == '0' + v / 10 % 10 &&
                       header[TEXT_PREFIX+2] == '0' + v % 10);
            }
            rt_drop_header_list(&value);
        } else {
            rt_release_reason_owned_header_native(&s->reason);
            s->reason = (ReasonPayload){0};
        }
        rt_catch_discard(s);
    }
    assert(!rt_scheduler_close_native_outcomes(s, node));
    drain_heap(s);
    assert(!s->frame->duties && !s->tasks && !s->heap && !s->stack);
}

void task_tests(State *s, unsigned workers) {
    Frame frame = {.stack_limit = MAX_STACK};
    s->frame = &frame;
    Duty node = {0};
    assert(rt_scheduler_open(s, &node, 0, MAX_STACK) == ERROR);
    assert(s->problem == E_DENIED && !s->tasks);
    rt_catch(s, NULL);
    assert(!rt_scheduler_open(s, &node, workers, MAX_STACK));
    assert(frame.duties == &node && s->tasks && node.payload && node.cleanup);
    uint64_t managed_guard[3] = {UINT64_C(0x123456789abcdef0), 0, UINT64_C(0xfedcba9876543210)};
    Value managed_arg = number(7), managed_out = {0};
    assert(!rt_task_spawn_managed_raw(s, managed_guard + 1, &managed_arg, product, VALUE_TASK));
    assert(managed_guard[0] == UINT64_C(0x123456789abcdef0) && managed_guard[1] &&
           managed_guard[2] == UINT64_C(0xfedcba9876543210));
    assert(!rt_task_await_managed_raw(s, &managed_out, managed_guard + 1));
    assert(managed_out.bits == 49 && !managed_guard[1] &&
           managed_guard[0] == UINT64_C(0x123456789abcdef0) && managed_guard[2] == UINT64_C(0xfedcba9876543210));
    check_jobs(s);
    check_values(s);
    Value n = number(91);
    Duty entry = {0};
    uint64_t child = 0;
    assert(!rt_task_spawn_managed_raw(s, &child, &n, broken, VALUE_TASK));
    assert(!rt_scheduler_open(s, &entry, 1, MAX_STACK));
    assert(rt_task_await_managed_raw(s, NULL, &child) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close(s, &entry));
    assert(rt_task_await_managed_raw(s, NULL, &child) == PANIC);
    assert(s->problem == P_ZERO && s->line == 91);
    rt_catch(s, NULL);
    if (workers == 1) {
        s->stack = MAX_STACK - TASK_RESERVE + 1;
        assert(!rt_task_spawn_managed_raw(s, &child, &n, product, VALUE_TASK));
        assert(rt_task_await_managed_raw(s, NULL, &child) == PANIC);
        assert(s->problem == P_STACK);
        rt_catch(s, NULL);
        s->stack = 0;
    }
    atomic_store(&calls, 0);
    for (unsigned i = 0; i < 401; ++i)
        assert(!rt_task_spawn_managed_raw(s, &child, &n, i == 42 ? broken : product, VALUE_TASK));
    assert(rt_scheduler_close(s, &node) == PANIC && !frame.duties && !s->tasks);
    assert(atomic_load(&calls) == 400 && s->problem == P_ZERO && s->line == 91);
    rt_catch(s, NULL);
    drain_heap(s);
    assert(!s->heap && !s->stack);
    assert(!rt_scheduler_open_words(s, &node, workers, MAX_STACK));
    check_word_jobs(s);
    check_word_jobs(s);
    check_product_packet_memory(s);
    if (workers > 1) {
        check_remote_word(s, false);
        check_shared_work_budget(s);
        check_shared_heap_limit(s);
    }
    check_compact_diagnostics(s, false);
    if (workers > 1) check_static_reason_transfer(s, false);
    uint64_t pair[2] = {7, 9}, error_line = 93;
    Value mixed[2] = {number(14), number(28)};
    assert(!rt_task_spawn_word_raw(s, &child, pair, word_pair, (1u << 16) | 2));
    assert(!rt_task_spawn_word_raw(s, &child, &error_line, word_broken, VALUE_TASK));
    assert(!rt_task_spawn_mixed_raw(s, &child, mixed, value_pair, (1u << 16) | 2));
    assert(rt_scheduler_close_words(s, &node) == PANIC);
    assert(s->problem == P_ZERO && s->line == 93);
    rt_catch(s, NULL);
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    assert(!rt_scheduler_open_values_mixed(s, &node, workers, MAX_STACK));
    if (workers > 1) check_remote_owned_reason(s);
    uint64_t values_handle = 0;
    assert(!rt_task_spawn_values_word_raw(s, &values_handle, pair, word_pair, (1u << 16) | 2));
    assert(!rt_task_spawn_values_mixed_raw(s, &child, mixed, value_pair, (1u << 16) | 2));
    TaskWord values_result = rt_task_await_values_word_raw(s, &values_handle);
    assert(!values_result.status && values_result.bits == 16 && !values_handle);
    Value value_result = {0};
    assert(!rt_task_await_values_mixed_raw(s, &value_result, &child) && value_result.bits == 42);
    assert(rt_task_spawn_values_word_raw(s, &values_handle, pair, word_header_custom,
                                        VALUE_TASK | TASK_LAYOUT_REASON_HEADERS) == ERROR);
    assert(s->problem == E_DENIED && !values_handle);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close_values_mixed(s, &node));
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    assert(!rt_scheduler_open_values_only(s, &node, workers, MAX_STACK));
    assert(!rt_task_spawn_values_raw(s, &values_handle, pair, word_custom, VALUE_TASK | TASK_LAYOUT_REASON_VALUES));
    values_result = rt_task_await_values_raw(s, &values_handle);
    assert(values_result.status == PANIC && s->problem == P_CUSTOM && !values_handle);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close_values_only(s, &node));
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    assert(!rt_scheduler_open_headers_only(s, &node, workers, MAX_STACK));
    if (workers > 1) check_remote_header_reason(s);
    uint64_t header_handle = 0;
    assert(!rt_task_spawn_headers_raw(s, &header_handle, pair, word_header_custom,
                                     VALUE_TASK | TASK_LAYOUT_REASON_HEADERS));
    TaskWord header_result = rt_task_await_headers_raw(s, &header_handle);
    assert(header_result.status == PANIC && s->problem == P_CUSTOM && !header_handle);
    Value header_reason = {0};
    rt_catch(s, &header_reason);
    assert(!header_reason.owner && header_reason.length == 11);
    for (unsigned j = 0; j < 11; ++j) assert(data(header_reason)[j] == (unsigned char)"task detail"[j]);
    release(header_reason);
    assert(!rt_task_spawn_headers_raw(s, &header_handle, &error_line, word_broken, VALUE_TASK));
    header_result = rt_task_await_headers_raw(s, &header_handle);
    assert(header_result.status == PANIC && s->problem == P_ZERO && !header_handle);
    rt_catch(s, NULL);
    assert(rt_task_spawn_headers_raw(s, &header_handle, pair, word_custom,
                                    VALUE_TASK | TASK_LAYOUT_REASON_VALUES) == ERROR);
    assert(s->problem == E_DENIED && !header_handle);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close_headers_only(s, &node));
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    assert(!rt_scheduler_open_codes_only(s, &node, workers, MAX_STACK));
    Allocation *scheduler_storage = (Allocation *)((unsigned char *)node.payload - offsetof(Allocation, data));
    scheduler_storage->references = 0;
    uint64_t code_handle = 0;
    assert(!rt_task_spawn_codes_raw(s, &code_handle, pair, word_pair, (1u << 16) | 2));
    Allocation *task_storage = (Allocation *)((unsigned char *)(uintptr_t)code_handle - offsetof(Allocation, data));
    task_storage->references = 0;
    TaskWord code_result = rt_task_await_codes_raw(s, &code_handle);
    assert(!code_result.status && code_result.bits == 16 && !code_handle);
    assert(rt_task_spawn_codes_raw(s, &code_handle, pair, word_custom,
                                  VALUE_TASK | TASK_LAYOUT_REASON_VALUES) == ERROR);
    assert(s->problem == E_DENIED && !code_handle);
    rt_catch(s, NULL);
    assert(rt_task_spawn_codes_raw(s, &code_handle, pair, word_header_custom,
                                  VALUE_TASK | TASK_LAYOUT_REASON_HEADERS) == ERROR);
    assert(s->problem == E_DENIED && !code_handle);
    rt_catch(s, NULL);
    assert(!rt_task_spawn_codes_raw(s, &code_handle, &error_line, word_broken, VALUE_TASK));
    code_result = rt_task_await_codes_raw(s, &code_handle);
    assert(code_result.status == PANIC && s->problem == P_ZERO && s->line == 93 && !code_handle);
    rt_catch(s, NULL);
    assert(!rt_task_spawn_codes_raw(s, &code_handle, pair, word_custom, VALUE_TASK));
    code_result = rt_task_await_codes_raw(s, &code_handle);
    assert(code_result.status == ERROR && s->problem == E_DENIED && !code_handle);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close_codes_only(s, &node));
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    assert(!rt_scheduler_open_words_only(s, &node, workers, MAX_STACK));
    if (workers > 1) check_remote_word(s, true);
    check_compact_diagnostics(s, true);
    if (workers > 1) check_static_reason_transfer(s, true);
    uint64_t guarded[3] = {UINT64_C(0x1122334455667788), 0, UINT64_C(0xfedcba9876543210)};
    assert(!rt_task_spawn_words_raw(s, guarded + 1, pair, word_pair, (1u << 16) | 2));
    assert(guarded[0] == UINT64_C(0x1122334455667788) && guarded[1] &&
           guarded[2] == UINT64_C(0xfedcba9876543210));
    Duty raw_node = {0};
    assert(!rt_scheduler_open_words_only(s, &raw_node, 1, MAX_STACK));
    TaskWord denied = rt_task_await_words_raw(s, guarded + 1);
    assert(denied.status == ERROR && s->problem == E_DENIED && guarded[1]);
    rt_catch(s, NULL);
    assert(!rt_scheduler_close_words_only(s, &raw_node));
    TaskWord raw_result = rt_task_await_words_raw(s, guarded + 1);
    assert(!raw_result.status && raw_result.bits == 16 && !guarded[1] &&
           guarded[0] == UINT64_C(0x1122334455667788) && guarded[2] == UINT64_C(0xfedcba9876543210));
    uint64_t scalar_handles[513] = {0};
    for (unsigned i = 0; i < 513; ++i) {
        uint64_t inputs[2] = {i, 2u*i};
        assert(!rt_task_spawn_words_raw(s, &scalar_handles[i], inputs, word_pair, (1u << 16) | 2));
    }
    for (unsigned i = 513; i; --i) {
        TaskWord result = rt_task_await_words_raw(s, &scalar_handles[i-1]);
        assert(!result.status && result.bits == 3u*(i-1) && !scalar_handles[i-1]);
    }
    assert(!rt_task_spawn_words_raw(s, &child, pair, word_pair, (1u << 16) | 2));
    assert(!rt_task_spawn_words_raw(s, &child, &error_line, word_broken, VALUE_TASK));
    assert(rt_scheduler_close_words_only(s, &node) == PANIC);
    assert(s->problem == P_ZERO && s->line == 93);
    rt_catch(s, NULL);
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    assert(!rt_scheduler_open_product_words(s, &node, workers, MAX_STACK));
    enum { PRODUCT = (3u << 16) | 2 };
    uint64_t product_handle = 0, product_out[5] = {UINT64_C(0x1122334455667788), 0, 0, 0, UINT64_C(0xaabbccdd11223344)};
    assert(!rt_task_spawn_product_words_raw(s, &product_handle, pair, word_void, 1));
    assert(rt_task_await_product_packet_raw(s, product_out + 1, &product_handle, 1) == ERROR);
    assert(s->problem == E_DENIED && product_handle);
    rt_catch(s, NULL);
    assert(!rt_task_await_product_packet_raw(s, product_out + 1, &product_handle, 0));
    assert(!product_handle && !product_out[1] && !product_out[2] && !product_out[3]);
    assert(!rt_task_spawn_product_words_raw(s, &product_handle, &error_line, word_broken, 1));
    assert(rt_task_await_product_packet_raw(s, NULL, &product_handle, 0) == PANIC);
    assert(!product_handle && s->problem == P_ZERO && s->line == 93);
    rt_catch(s, NULL);
    assert(!rt_task_spawn_product_words_raw(s, &product_handle, pair, word_product, PRODUCT));
    TaskWord wrong_product = rt_task_await_product_word_raw(s, &product_handle);
    assert(wrong_product.status == ERROR && s->problem == E_DENIED && product_handle);
    rt_catch(s, NULL);
    assert(rt_task_await_product_packet_raw(s, product_out + 1, &product_handle, 2) == ERROR);
    assert(s->problem == E_DENIED && product_handle);
    rt_catch(s, NULL);
    assert(!rt_task_await_product_packet_raw(s, product_out + 1, &product_handle, 3));
    assert(!product_handle && product_out[1] == 16 && product_out[2] == 63 && product_out[3] == 7 &&
           product_out[0] == UINT64_C(0x1122334455667788) && product_out[4] == UINT64_C(0xaabbccdd11223344));
    assert(!rt_task_spawn_product_words_raw(s, &product_handle, pair, word_pair, (1u << 16) | 2));
    TaskWord scalar = rt_task_await_product_word_raw(s, &product_handle);
    assert(!scalar.status && scalar.bits == 16 && !product_handle);
    assert(!rt_task_spawn_product_words_raw(s, &product_handle, &error_line, word_broken, (3u << 16) | 1));
    assert(rt_task_await_product_packet_raw(s, product_out + 1, &product_handle, 3) == PANIC);
    assert(!product_handle && s->problem == P_ZERO && product_out[1] == 16 && product_out[2] == 63 && product_out[3] == 7);
    rt_catch(s, NULL);
    assert(!rt_task_spawn_product_words_raw(s, &product_handle, pair, word_product, PRODUCT));
    assert(!rt_scheduler_close_product_words(s, &node));
    drain_heap(s);
    assert(!frame.duties && !s->tasks && !s->heap && !s->stack);
    check_unique_text_results(s, workers, &node);
    check_mixed_unique_text_results(s, workers, &node);
    check_native_outcomes(s, workers, &node);
    native_outcome_task_matrix(s, workers, &node);
    assert(!frame.duties);
    s->frame = NULL;
}
