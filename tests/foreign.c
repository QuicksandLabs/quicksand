#include "runtime.h"
#include "foreign.h"
#include <assert.h>
#include <stdlib.h>

void rt_foreign(Entry, ForeignFrame *, const uint64_t *, const ForeignPlan *);

void rt_word_foreign(WordEntry, ForeignFrame *, const uint64_t *, const ForeignPlan *);

typedef struct {
    int16_t count;
    uint64_t value;
    unsigned char enabled;
} Triple;

static unsigned calls;

static int packed(State *s, Value *out, Value *args) {
    assert(args[0].bits == (uint64_t)(int64_t)-7);
    assert(args[1].bits == UINT64_MAX);
    assert(!out[0].bits && !out[1].bits && !out[0].owner && !out[1].owner);
    ++calls;
    if (!args[2].bits) {
        s->line = 39;
        s->problem = P_INDEX;
        return PANIC;
    }
    out[0] = args[1];
    out[1] = args[3];
    return OK;
}

static int packed_words(State *s, uint64_t *out, const uint64_t *args) {
    assert(args[0] == (uint64_t)(int64_t)-7);
    assert(args[1] == UINT64_MAX);
    assert(!out[0] && !out[1]);
    ++calls;
    if (!args[2]) {
        s->line = 39;
        s->problem = P_INDEX;
        return PANIC;
    }
    out[0] = args[1];
    out[1] = args[3];
    return OK;
}

static void call_foreign(bool native, bool entry, ForeignFrame *frame,
                         const uint64_t *stack, const ForeignPlan *plan) {
    if (native) rt_word_foreign(entry ? packed_words : NULL, frame, stack, plan);
    else rt_foreign(entry ? packed : NULL, frame, stack, plan);
}

static void check_foreign(bool native) {
    calls = 0;
    enum { COUNT = 4, EXTRA = 2, SLOTS = COUNT + EXTRA };
    unsigned pointers = 3;
    ForeignFrame *frame = calloc(1, sizeof(*frame) + SLOTS * (native ? sizeof(uint64_t) : sizeof(Value)));
    ForeignPlan *plan = calloc(1, sizeof(*plan) + pointers * sizeof(ForeignBuffer) + SLOTS * sizeof(ForeignField));
    assert(frame && plan);
    plan->arguments = COUNT;
    plan->results = EXTRA;
    plan->pointers = pointers;
    plan->checked = plan->split = true;
    plan->line = 11;
    plan->wrong_thread = 0xc009;
    plan->outcomes = ERROR | PANIC;
    plan->order[P_INDEX] = 4;
    plan->order[E_BAD_VALUE] = 2;
    plan->buffers[0] = (ForeignBuffer){1, 4, 4, FOREIGN_WRITE};
    plan->buffers[1] = (ForeignBuffer){0, 16, 8, FOREIGN_WRITE};
    plan->buffers[2] = (ForeignBuffer){FOREIGN_STACK, sizeof(Triple), _Alignof(Triple), FOREIGN_READ};
    ForeignField *fields = (ForeignField *)(void *)(plan->buffers + pointers);
    fields[0] = (ForeignField){FOREIGN_STACK, offsetof(Triple, count), I16, true};
    fields[1] = (ForeignField){FOREIGN_STACK, offsetof(Triple, value), U64, true};
    fields[2] = (ForeignField){FOREIGN_STACK, offsetof(Triple, enabled), BOOL, true};
    fields[3] = (ForeignField){FOREIGN_FP, 4, I32, false};
    fields[4] = (ForeignField){0, 0, U64, true};
    fields[5] = (ForeignField){0, 8, I64, true};
    unsigned line = 0;
    Triple input = {-7, UINT64_MAX, 0};
    uint64_t result[] = {11, 13};
    uint64_t stack = (uintptr_t)&input;
    frame->words[0] = (uintptr_t)result;
    frame->words[1] = (uintptr_t)&line;
    frame->words[FOREIGN_FP] = UINT64_C(0xffffffff00000001);
    for (unsigned flag = 0; flag < 256; ++flag) {
        input.enabled = (unsigned char)flag;
        call_foreign(native, true, frame, &stack, plan);
        unsigned tag = !flag ? 0xc004 : flag == 1 ? 0 : 0x8002;
        assert(frame->result[0] == tag);
        assert(line == (flag < 2 ? 39u : 11u));
        assert(result[0] == (flag ? UINT64_MAX : 11));
        assert(result[1] == (flag ? UINT64_MAX : 13));
    }
    assert(calls == 2);
    input.enabled = 1;
    call_foreign(native, false, frame, &stack, plan);
    assert(frame->result[0] == 0xc009 && line == 11);
    for (unsigned offset = 0; offset < sizeof(input); ++offset) {
        frame->words[0] = (uintptr_t)&input + offset;
        call_foreign(native, true, frame, &stack, plan);
        assert(frame->result[0] == 0x8002 && line == 11);
    }
    frame->words[0] = (uintptr_t)result;
    for (unsigned offset = 0; offset < sizeof(result); ++offset) {
        frame->words[1] = (uintptr_t)result + offset;
        call_foreign(native, true, frame, &stack, plan);
        assert(frame->result[0] == 0x8002);
        assert(result[0] == UINT64_MAX && result[1] == UINT64_MAX);
    }
    assert(calls == 2);
    free(frame);
    free(plan);
}

void foreign_tests(void) {
    check_foreign(false);
    check_foreign(true);
}
