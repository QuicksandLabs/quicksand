#include "outcome_worker.h"
#include "task_layout.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

void rt_catch(State *s, Value *dst);

enum { SUCCEED, FAIL_TYPED, PANIC_TYPED, FAIL_PLAIN, PANIC_PLAIN, LEAVE_FAILING, LEAVE_PANICKING, KINDS,
       FAIL_HERE, TASKS = 1201, TEXT = 90, PAIR = (1u << 16) | 2 };

typedef struct {
    unsigned char *text;
    int64_t code;
} Broken;

static const struct {
    WorkerPlan plan;
    uint64_t error_length;
    char error[8];
    uint64_t panic_length;
    char panic[8];
} work_plan = {{0, sizeof(Broken), 16}, 6, "Broken", 4, "Halt"};

static uint64_t break_down(State *s, unsigned char *payload, unsigned code, unsigned family) {
    Broken broken = {.code = code};
    assert(reserve_whole_text(s, &broken.text, TEXT, TEXT));
    uint64_t length = TEXT;
    memcpy(broken.text, &length, sizeof(length));
    memset(whole_text_chars(broken.text), 'a' + (int)(code % 26), TEXT);
    whole_text_chars(broken.text)[TEXT] = 0;
    memcpy(payload, &broken, sizeof(broken));
    s->tag = family;
    s->problem = family == PANIC ? P_CUSTOM : E_CUSTOM;
    return (family == PANIC ? OUTCOME_PANIC_TAG : OUTCOME_ERROR_TAG) | outcome_owned_bit(0);
}

static uint64_t work(State *s, Value *out, Value *args, Value *unused, unsigned char *payload);

/* The same worker, with its scalars in packed words. */
static uint64_t word_work(State *s, Value *out, Value *args, Value *unused, unsigned char *payload) {
    const uint64_t *words = (const uint64_t *)(const void *)args;
    Value inputs[2] = {number(words[0]), number(words[1])}, result = {0};
    uint64_t status = work(s, &result, inputs, unused, payload);
    if (!status) *(uint64_t *)(void *)out = result.bits;
    return status;
}

static bool packed(unsigned code) {
    return code % 2;
}

static int spawn_packet(State *s, Value *handle, unsigned kind, unsigned code, unsigned state) {
    Value args[2] = {number(kind), number(code)};
    uint64_t words[2] = {kind, code};
    Entry entry = (Entry)(void (*)(void))(packed(code) ? word_work : work);
    if (!packed(code)) return rt_task_spawn_outcomes(s, handle, args, entry, PAIR | state, &work_plan.plan);
    if (code % 4 == 1) return rt_task_spawn_outcomes_word(s, handle, words, entry, PAIR | TASK_LAYOUT_REASON_VALUES | state,
                                                          &work_plan.plan);
    // Here a reason is only ever the name of a type.
    return rt_task_spawn_outcomes_word_raw(s, &handle->bits, words, entry, PAIR | TASK_LAYOUT_REASON_HEADERS | state,
                                           &work_plan.plan);
}

static int spawn(State *s, Value *handle, unsigned kind, unsigned code) {
    return spawn_packet(s, handle, kind, code, TASK_STATE);
}

static uint64_t receive(State *s, Value *out, Value *handle, unsigned code, unsigned char *payload) {
    if (!packed(code)) return rt_task_await_outcome(s, out, &handle->bits, sizeof(Broken), payload);
    OutcomeWord word = rt_task_await_outcome_word(s, &handle->bits, sizeof(Broken), payload);
    *out = number(word.bits);
    return word.status;
}

static uint64_t work(State *s, Value *out, Value *args, Value *unused, unsigned char *payload) {
    (void)unused;
    unsigned kind = (unsigned)args[0].bits, code = (unsigned)args[1].bits;
    s->line = code;
    switch (kind) {
    case FAIL_TYPED: return break_down(s, payload, code, ERROR);
    case FAIL_HERE: return break_down(s, payload, s->root ? code + 1 : code, ERROR);
    case PANIC_TYPED: return break_down(s, payload, code, PANIC);
    case FAIL_PLAIN: return (unsigned)failure(s, E_DENIED);
    case PANIC_PLAIN: return (unsigned)failure(s, P_ZERO);
    case LEAVE_FAILING: case LEAVE_PANICKING:
        for (unsigned j = 0; j < 2; ++j) {
            Value child = {0};
            assert(!spawn(s, &child, kind == LEAVE_FAILING ? FAIL_TYPED : PANIC_TYPED, code));
        }
        break;
    default: break;
    }
    *out = number(code * 3u);
    return OUTCOME_OK_TAG;
}

/* The caller of an awaiting function reads the payload, then ends the failure. */
static void received(State *s, uint64_t status, const unsigned char *payload, unsigned kind, unsigned code) {
    bool typed = kind == FAIL_TYPED || kind == PANIC_TYPED || kind == LEAVE_FAILING || kind == LEAVE_PANICKING;
    bool panics = kind == PANIC_TYPED || kind == PANIC_PLAIN || kind == LEAVE_PANICKING;
    assert(s->tag == (panics ? PANIC : ERROR) && s->line == code);
    assert(typed_failure(status) == typed && !s->reason.address);
    if (typed) {
        Broken broken;
        memcpy(&broken, payload, sizeof(broken));
        assert(outcome_tag_family((uint16_t)status) == s->tag && broken.code == code);
        assert(whole_text_length(broken.text) == TEXT);
        for (unsigned j = 0; j < TEXT; ++j) assert(whole_text_chars(broken.text)[j] == 'a' + code % 26);
        release_outcome_cells(payload, outcome_status_owned(status));
    } else assert(status == s->tag && s->problem == (panics ? P_ZERO : E_DENIED));
    rt_catch(s, NULL);
}

static bool reason_is(const ReasonPayload *reason, const char *name) {
    size_t length = strlen(name);
    return reason->address && !reason->span && whole_text_length(reason->address) == length &&
           !memcmp(reason->address + TEXT_PREFIX, name, length);
}

static void awaited(State *s, bool typed) {
    Value *handles = calloc(TASKS, sizeof(*handles));
    assert(handles);
    for (unsigned j = 0; j < TASKS; ++j) assert(!spawn(s, handles + j, j % KINDS, j));
    for (unsigned j = 0; j < TASKS; ++j) {
        unsigned index = j * 997u % TASKS, kind = index % KINDS;
        Value out = {0};
        _Alignas(16) unsigned char payload[sizeof(Broken)];
        if (typed) {
            uint64_t status = receive(s, &out, handles + index, index, payload);
            assert(!handles[index].bits);
            if (kind == LEAVE_FAILING || kind == LEAVE_PANICKING) assert(s->secondary.tag == s->tag);
            if (kind == SUCCEED) assert(!status && !s->tag && out.bits == index * 3u);
            else received(s, status, payload, kind, index);
        } else {
            int status = rt_task_await_outcomes(s, &out, handles + index);
            assert(status == (int)s->tag && !handles[index].bits && (kind == SUCCEED) == !status);
            if (kind == FAIL_TYPED || kind == LEAVE_FAILING) assert(reason_is(&s->reason, "Broken"));
            if (kind == PANIC_TYPED || kind == LEAVE_PANICKING) assert(reason_is(&s->reason, "Halt"));
            if (status) rt_catch(s, NULL);
        }
    }
    free(handles);
}

static void open(State *s, Value scope[2], unsigned workers) {
    Value count = number(workers);
    assert(!rt_scheduler_open_outcomes(s, scope, &count, scope + 1, MAX_STACK));
}

static void closed(State *s) {
    assert(!s->tag && !s->tasks && !s->frame->duties);
    drain_heap(s);
    assert(!s->heap);
}

/* The scope reports its first failure, unless a later task panics. */
static void abandoned(State *s, unsigned workers) {
    static const struct {
        unsigned kinds[3], reported;
        const char *secondary;
        bool more;
    } cases[] = {
        {{SUCCEED, SUCCEED, SUCCEED}, 3, NULL, false},
        {{SUCCEED, FAIL_TYPED, SUCCEED}, 1, NULL, false},
        {{FAIL_TYPED, FAIL_TYPED, SUCCEED}, 0, "Broken", false},
        {{FAIL_TYPED, PANIC_TYPED, FAIL_TYPED}, 1, "Broken", true},
        {{PANIC_TYPED, FAIL_TYPED, PANIC_TYPED}, 0, "Broken", true},
        {{FAIL_PLAIN, FAIL_TYPED, SUCCEED}, 0, "Broken", false},
        {{FAIL_TYPED, PANIC_PLAIN, SUCCEED}, 1, "Broken", false},
        {{FAIL_TYPED, SUCCEED, LEAVE_PANICKING}, 2, "Broken", true}
    };
    for (size_t j = 0; j < sizeof(cases) / sizeof(*cases); ++j)
        for (unsigned typed = 0; typed < 2; ++typed) {
            Value scope[2] = {{0}, {0}}, child = {0};
            open(s, scope, workers);
            for (unsigned k = 0; k < 3; ++k) assert(!spawn(s, &child, cases[j].kinds[k], 40 + k));
            _Alignas(16) unsigned char payload[sizeof(Broken)];
            uint64_t status = typed ? rt_scheduler_close_outcome(s, &scope->bits, scope + 1, sizeof(payload), payload) :
                                      (unsigned)rt_scheduler_close_outcomes(s, scope, scope + 1);
            assert(s->secondary.more == cases[j].more);
            if (cases[j].secondary) assert(s->secondary.tag && reason_is(&s->secondary.reason, cases[j].secondary));
            else assert(!s->secondary.tag);
            unsigned first = cases[j].reported;
            if (first == 3) assert(!status);
            else if (typed) received(s, status, payload, cases[j].kinds[first], 40 + first);
            else {
                assert(s->tag && s->line == 40 + first);
                rt_catch(s, NULL);
            }
            closed(s);
        }
}

/* A failure in flight leaves the scope first. Only a panic replaces it, and
 * then the frame that opened the scope takes that panic's payload. */
static void unwound(State *s, unsigned workers) {
    static const struct {
        unsigned pending, kinds[2], reported;
        const char *secondary;
    } cases[] = {
        {E_DENIED, {SUCCEED, SUCCEED}, 2, NULL},
        {E_DENIED, {FAIL_TYPED, SUCCEED}, 2, "Broken"},
        {E_DENIED, {FAIL_TYPED, PANIC_TYPED}, 1, NULL},
        {E_DENIED, {PANIC_TYPED, PANIC_TYPED}, 0, NULL},
        {E_DENIED, {PANIC_PLAIN, PANIC_TYPED}, 0, NULL},
        {P_ZERO, {PANIC_TYPED, FAIL_TYPED}, 2, "Halt"},
        {P_ZERO, {LEAVE_PANICKING, SUCCEED}, 2, "Halt"}
    };
    for (size_t j = 0; j < sizeof(cases) / sizeof(*cases); ++j) {
        Value scope[2] = {{0}, {0}}, checkpoint = number(s->frame->duties), child = {0};
        open(s, scope, workers);
        for (unsigned k = 0; k < 2; ++k) assert(!spawn(s, &child, cases[j].kinds[k], 60 + k));
        s->line = 59;
        failure(s, cases[j].pending);
        rt_unwind(s, &checkpoint);
        if (cases[j].secondary) assert(reason_is(&s->secondary.reason, cases[j].secondary));
        _Alignas(16) unsigned char payload[sizeof(Broken)];
        uint64_t status = rt_scheduler_failure(s, &scope->bits, sizeof(payload), payload);
        assert(!scope->bits);
        unsigned first = cases[j].reported;
        if (first == 2) {
            assert(status == s->tag && s->line == 59 && s->problem == cases[j].pending);
            rt_catch(s, NULL);
        } else received(s, status, payload, cases[j].kinds[first], 60 + first);
        closed(s);
    }
}

static int plain_sum(State *s, Value *out, Value *args) {
    (void)s;
    *out = number(args[0].bits + args[1].bits);
    return OK;
}

static int word_sum(State *s, Value *out, Value *args) {
    (void)s;
    const uint64_t *words = (const uint64_t *)(const void *)args;
    *(uint64_t *)(void *)out = words[0] + words[1];
    return OK;
}

/* Tasks without typed failures share the scheduler. */
static void mixed(State *s, unsigned workers) {
    Value scope[2] = {{0}, {0}}, handles[90] = {{0}};
    open(s, scope, workers);
    for (unsigned j = 0; j < 90; ++j) {
        Value args[2] = {number(j), number(5)};
        uint64_t words[2] = {j, 7};
        if (j % 3 == 0) assert(!spawn(s, handles + j, FAIL_TYPED, j));
        else if (j % 3 == 1) assert(!rt_task_spawn_outcomes(s, handles + j, args, plain_sum, PAIR, NULL));
        else assert(!rt_task_spawn_outcomes_word(s, handles + j, words, word_sum, PAIR, NULL));
    }
    // A layout that does not match the task is refused, and the task remains.
    _Alignas(16) unsigned char unused[sizeof(Broken)];
    uint64_t words[2] = {SUCCEED, 1}, refused = 0;
    assert(rt_task_await_outcome_word(s, &handles[0].bits, sizeof(unused), unused).status == ERROR);
    assert(s->problem == E_DENIED && handles[0].bits);
    rt_catch(s, NULL);
    assert(rt_task_spawn_outcomes_word_raw(s, &refused, words, word_sum, PAIR, &work_plan.plan) == ERROR && !refused);
    rt_catch(s, NULL);
    for (unsigned j = 90; j-- > 0;) {
        Value out = {0};
        _Alignas(16) unsigned char payload[sizeof(Broken)];
        if (j % 3 == 0) received(s, receive(s, &out, handles + j, j, payload), payload, FAIL_TYPED, j);
        else if (j % 3 == 1) assert(!rt_task_await_outcomes(s, &out, handles + j) && out.bits == j + 5);
        else {
            TaskWord word = rt_task_await_outcomes_word(s, handles + j);
            assert(!word.status && word.bits == j + 7);
        }
    }
    assert(!rt_scheduler_close_outcomes(s, scope, scope + 1));
    closed(s);
}

/* A packet without room for a heap cannot hand over what another worker owns. */
static void unprepared(State *s, unsigned workers) {
    Value scope[2] = {{0}, {0}}, handles[300] = {{0}};
    open(s, scope, workers);
    for (unsigned j = 0; j < 300; ++j) {
        assert(!spawn_packet(s, handles + j, FAIL_HERE, j, 0));
    }
    for (unsigned j = 0; j < 300; ++j) {
        _Alignas(16) unsigned char payload[sizeof(Broken)];
        Value out = {0};
        uint64_t status = receive(s, &out, handles + j, j, payload);
        assert(workers > 1 || typed_failure(status));
        if (typed_failure(status)) received(s, status, payload, FAIL_TYPED, j);
        else {
            assert(status == ERROR && s->problem == E_DENIED && !s->reason.address);
            rt_catch(s, NULL);
        }
    }
    assert(!rt_scheduler_close_outcomes(s, scope, scope + 1));
    closed(s);
}

void outcome_task_tests(State *s, unsigned workers) {
    Frame frame = {.stack_limit = MAX_STACK};
    s->frame = &frame;
    for (unsigned typed = 0; typed < 2; ++typed) {
        Value scope[2] = {{0}, {0}};
        open(s, scope, workers);
        awaited(s, typed);
        assert(!rt_scheduler_close_outcomes(s, scope, scope + 1));
        closed(s);
    }
    abandoned(s, workers);
    unwound(s, workers);
    mixed(s, workers);
    unprepared(s, workers);
    s->frame = NULL;
}
