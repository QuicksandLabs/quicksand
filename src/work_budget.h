#ifndef QS_WORK_BUDGET_H
#define QS_WORK_BUDGET_H

#include <stdbool.h>
#include <stdint.h>

/* One record per lexical fuel scope. The parent chain is an aggregate
 * ceiling: a successfully charged unit counts against every enclosing
 * scope. Callers synchronize access with the shared execution's lock
 * when scopes are reachable from multiple scheduler lanes. */
typedef struct __attribute__((may_alias)) WorkBudget {
    struct WorkBudget *parent;
    uint64_t *credit;
    uint64_t initial, remaining;
} WorkBudget;

static inline bool work_budget_charge(WorkBudget *scope) {
    for (WorkBudget *b = scope; b; b = b->parent)
        if (!b->remaining) return false;
    for (WorkBudget *b = scope; b; b = b->parent) --b->remaining;
    return true;
}

static inline uint64_t work_budget_spent(const WorkBudget *scope) {
    return scope->initial - scope->remaining;
}

#endif
