#include "runtime.h"

int rt_random(State *s, Value *dst) {
    int32_t result;
    long n;
    do n = linux_call(318, (long)(uintptr_t)&result, sizeof(result), 0, 0, 0, 0); while (n == -4);
    if (n != (long)sizeof(result)) return failure(s, E_RANDOM);
    replace(dst, number((uint64_t)(int64_t)result));
    return OK;
}

static int return_credit(State *s, Value *unused, Value *meta) {
    (void)unused;
    Value *credit = (Value *)(uintptr_t)meta->bits;
    credit->bits -= (uint64_t)meta->length - s->work;
    s->work += (uint64_t)meta->stride;
    return OK;
}

int rt_enter_scope(State *s, Value *node, Value *arg, Value *meta, unsigned kind) {
    if (kind == SCOPE_ARENA || kind == SCOPE_POOL)
        return enter_region(s, node, meta, kind, arg->bits);
    if (kind != SCOPE_FUEL || arg->bits > INT64_MAX) return failure(s, E_BUDGET);
    uint64_t admitted = arg->bits < s->work ? arg->bits : s->work;
    *meta = (Value){.bits = (uintptr_t)arg, .length = (int64_t)admitted,
                    .stride = (int64_t)(s->work - admitted)};
    s->work = admitted;
    rt_track(s, node, meta, return_credit);
    return OK;
}

void rt_exit_scope(State *s, Value *node) {
    Entry cleanup = (Entry)(uintptr_t)node->stride;
    Value *meta = (Value *)(uintptr_t)node->length;
    rt_consume(s, node);
    cleanup(s, NULL, meta);
}

int rt_charge_work(State *s) {
    if (!s->work) return failure(s, E_BUDGET);
    --s->work;
    return OK;
}
