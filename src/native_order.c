#include "compiler.h"
#include "coverage.h"

typedef struct Path {
    Instruction *first, *last;
    struct Path *parent, *next;
} Path;

static void append_instruction(Path *path, Instruction *op, CoverPlan *plan) {
    if (op->op == LABEL && path->last && path->last->op == JUMP &&
        path->last->imm == 1 && path->last->target == op->target) {
        *path->last = *op;
        path->last->next = NULL;
        return;
    }
    Instruction *copy = allocate(sizeof(Instruction));
    *copy = *op;
    if (plan) cover_copy(plan, copy, op);
    copy->next = NULL;
    if (path->last) path->last->next = copy;
    else path->first = copy;
    path->last = copy;
}

Instruction *cover_order(Instance *fn, CoverPlan *plan) {
    if (!fn->has_cold) return fn->first;
    Path hot = {0};
    Path *active = &hot, *last = &hot;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == LABEL && op->target->resume) {
            if (!active->parent || !active->last || active->last->op != JUMP)
                fatal("unbalanced out-of-line path");
            active = active->parent;
        }
        if (op->op == LABEL && op->target->detached) {
            last->next = allocate(sizeof(Path));
            last = last->next;
            last->parent = active;
            active = last;
        }
        append_instruction(active, op, plan);
    }
    if (active != &hot || !hot.last) fatal("unterminated out-of-line path");
    if (hot.last->op != FINISH && hot.last->op != JUMP && hot.last->op != FAIL && hot.last->op != PROPAGATE) {
        Instruction leave = {.op = JUMP, .token = fn->function->name};
        append_instruction(&hot, &leave, NULL);
    }
    for (Path *path = &hot; path->next; path = path->next) path->last->next = path->next->first;
    return hot.first;
}

Instruction *native_order(Instance *fn) {
    return cover_order(fn, NULL);
}
