#ifndef QS_NOTEBOOK_PLAN_H
#define QS_NOTEBOOK_PLAN_H

#include "notebook.h"
#include "effects.h"

typedef struct {
    unsigned effects, test_effects, changes;
    bool executes, tests, uncertain;
} CellState;

typedef struct {
    Source *source;
    CellState *states;
    unsigned count, words;
    uint64_t *edges;
    NotebookCell *target;
    unsigned effects, required;
    unsigned char *selected;
} CellPlan;

static inline bool notebook_depends(CellPlan *plan, unsigned cell, unsigned prior) {
    return (plan->edges[cell * plan->words + prior / 64] >> (prior % 64)) & 1u;
}

void notebook_dependencies(CellPlan *plan, Program *program);
void notebook_report(CellPlan *plan, const char *identity, bool json);

#endif
