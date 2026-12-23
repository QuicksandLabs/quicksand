#include "work_budget.h"
#include <assert.h>
#include <stddef.h>

extern uint64_t nondet_uint64_t(void);

static WorkBudget arbitrary(WorkBudget *parent) {
    uint64_t initial = nondet_uint64_t(), remaining = nondet_uint64_t();
    __ESBMC_assume(initial <= INT64_MAX && remaining <= initial);
    return (WorkBudget){.parent = parent, .initial = initial, .remaining = remaining};
}

int main(void) {
    WorkBudget root = arbitrary(NULL);
    WorkBudget middle = arbitrary(&root);
    WorkBudget leaf = arbitrary(&middle);
    uint64_t a = root.remaining, b = middle.remaining, c = leaf.remaining;
    bool admitted = a && b && c;
    bool charged = work_budget_charge(&leaf);
    assert(charged == admitted);
    assert(root.remaining == a - charged);
    assert(middle.remaining == b - charged);
    assert(leaf.remaining == c - charged);
    assert(root.remaining <= root.initial);
    assert(middle.remaining <= middle.initial);
    assert(leaf.remaining <= leaf.initial);
    assert(work_budget_spent(&root) == root.initial - a + charged);
    assert(work_budget_spent(&middle) == middle.initial - b + charged);
    assert(work_budget_spent(&leaf) == leaf.initial - c + charged);

    // A sibling competes for the common parent. Failed admission leaves
    // every scope unchanged, and no child can mint shared credit.
    WorkBudget sibling = arbitrary(&root);
    uint64_t parent = root.remaining, sibling_before = sibling.remaining;
    uint64_t middle_before = middle.remaining, leaf_before = leaf.remaining;
    bool second = work_budget_charge(&sibling);
    assert(second == (parent && sibling_before));
    assert(root.remaining == parent - second);
    assert(sibling.remaining == sibling_before - second);
    assert(middle.remaining == middle_before && leaf.remaining == leaf_before);
    assert(work_budget_spent(&root) <= root.initial);
    return 0;
}
