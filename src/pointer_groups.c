#include "compiler.h"

typedef struct ProjectionUse {
    int descriptor, birth;
    struct ProjectionUse *next;
} ProjectionUse;

static int replaced_group(Instruction *op) {
    switch (op->op) {
    case COPY: case NEW_LIST: case EXTEND: case INSERT: case APPEND:
    case ROW_NEW: case ROW_CLEAR: case ROW_EXTEND: case ROW_INSERT: case ROW_APPEND:
        return op->dst;
    case POP: case REMOVE: case ROW_REMOVE: return op->a;
    default: return 0;
    }
}

void project_lifetimes(Instance *fn) {
    ProjectionUse **uses = allocate((size_t)fn->slots * sizeof(*uses));
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->block = pc;
        int anchor = op->op == POINTER_VIEW ? op->a :
                     op->op == WRITE_BINDING && op->imm == PAYLOAD_USE ? op->b : 0;
        if (!anchor) continue;
        ProjectionUse *item = allocate(sizeof(*item));
        *item = (ProjectionUse){op->dst, pc, uses[anchor]};
        uses[anchor] = item;
    }
    int first_loop = pc + 1;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op != LABEL && op->target && op->target->block < pc && op->target->block < first_loop)
            first_loop = op->target->block;
    }
    unsigned work = 0;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        int slot = replaced_group(op);
        if (!slot) continue;
        for (ProjectionUse *u = uses[slot]; u; u = u->next) {
            if (++work > MAX_TOKENS) error(op->token, "child group lifetime analysis limit reached");
            if (pc < u->birth && pc < first_loop) continue;
            Instruction *move = allocate(sizeof(*move));
            *move = (Instruction){.op = MOVE_BINDING, .token = op->token,
                                  .dst = u->descriptor, .next = op->next};
            op->next = move;
            op = move;
        }
    }
}
