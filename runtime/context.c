#include "runtime.h"

ScalarNumber rt_random_native(State *s) {
    int32_t result;
    long n;
    do n = linux_call(318, (long)(uintptr_t)&result, sizeof(result), 0, 0, 0, 0); while (n == -4);
    if (n != (long)sizeof(result)) {
        failure(s, E_RANDOM);
        return (ScalarNumber){.reason = E_RANDOM};
    }
    return (ScalarNumber){.bits = (uint64_t)(int64_t)result};
}

_Static_assert(sizeof(WorkBudget) == SLOT_SIZE, "native work budget scope layout");

static int return_credit(State *s, Value *unused, Value *meta) {
    (void)unused;
    WorkBudget *scope = (WorkBudget *)(void *)meta;
#ifdef QS_THREADS
    // Finish all jobs borrowing the current scope before returning the
    // credit or allowing its caller-owned stack record to disappear.
    if (s->finish_budget_tasks) s->finish_budget_tasks(s, scope);
#endif
    uint64_t spent = work_budget_spent(scope);
    *scope->credit -= spent;
    s->budget = scope->parent;
    // The legacy frame cleanup traverses its generic slots after scope
    // duties have run. Clear the typed scope record before that traversal.
    *meta = (Value){0};
    return OK;
}

int rt_enter_scope(State *s, Value *node, Value *arg, Value *meta, unsigned kind) {
    if (kind == SCOPE_ARENA || kind == SCOPE_POOL)
        return enter_region(s, node, meta, kind, arg->bits);
    if (kind != SCOPE_FUEL || arg->bits > INT64_MAX) return failure(s, E_BUDGET);
    uint64_t initial = arg->bits;
    WorkBudget *scope = (WorkBudget *)(void *)meta;
    *scope = (WorkBudget){.parent = s->budget, .credit = &arg->bits, .initial = initial, .remaining = initial};
    s->budget = scope;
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
    if (!s->budget) return OK;
#ifdef QS_THREADS
    unsigned *lock = &heap_root(s)->work_lock;
    stream_lock(lock);
#endif
    bool charged = work_budget_charge(s->budget);
#ifdef QS_THREADS
    stream_unlock(lock);
#endif
    return charged ? OK : failure(s, E_BUDGET);
}
