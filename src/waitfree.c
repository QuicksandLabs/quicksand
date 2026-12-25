#include "effects.h"
#include "trial.h"

static bool fixed_value(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL || vector_type(type) || type == ATOMIC_REF;
}

static const char *unbounded(Instruction *op) {
    if (op->op != FAIL && op->op != INVOKE && (op->reasons & (1u << E_MEMORY))) return "allocation";
    switch (op->op) {
    case TRIAL:
        return op->trial->action == SIM_STEP ? NULL : "operation without a finite step bound";
    case ATOMIC_OP: {
        unsigned action = (op->imm >> 8) & 255;
        if (action >= ATOM_ADD && action <= ATOM_FETCH_SUB && !(op->imm & WRAP))
            return "checked atomic arithmetic can retry";
        return NULL;
    }
    case COPY: case COMPARE:
        return fixed_value(instruction_type(op->imm)) ? NULL : "variable-size value operation";
    case CONSTANT: case CONVERT: case MATH: case LABEL: case JUMP: case IF_COMPARE:
    case IF_FALSE: case IF_TRUE: case IF_TAG: case IF_REASON: case IF_CPU: case CPU_VALUE:
    case POINTER_ADDRESS: case POINTER_OFFSET: case POINTER_LOAD: case POINTER_STORE:
    case ATOMIC_ADDRESS: case CHECK_SCOPE: case INVOKE: case FINISH: case INTRINSIC:
    case TAIL_DEPTH: case PIN: case UNPIN: case PROOF_SITE: case PROOF_OLD:
    case VECTOR_BUILD: case VECTOR_SPLAT: case VECTOR_MATH: case VECTOR_COMPARE: case VECTOR_SELECT:
    case VECTOR_REDUCE: case VECTOR_SQRT: case VECTOR_FMA:
    case CHECK_INDEX: case LENGTH: case PREFETCH: case ITER_BEGIN: case ITER_NEXT: case ITER_END:
    case COV_MATCH: case COV_SAMPLE:
        return NULL;
    case GET: case ITER_LOAD:
        return fixed_value(element(instruction_type(op->imm))) ? NULL : "variable-size element access";
    case PROPAGATE: case FAIL: case CATCH:
        return op->a ? "dynamic failure payload" : NULL;
    case THREAD_START: case THREAD_JOIN: case GROUP_ENTER: case GROUP_ADD: case GROUP_EXIT:
    case TASK_SPAWN: case TASK_AWAIT: case SCHED_OPEN: case SCHED_CLOSE: case PAR_FOR:
        return "blocking or scheduling operation";
    case PRINT: case INPUT: case INPUT_INT: case DISPLAY:
        return "blocking I/O";
    default:
        return "operation without a finite step bound";
    }
}

static bool bounded_call(Instance *caller, Instruction *op, Instance *callee) {
    return caller == callee && !op->tail && caller->function->recursion;
}

void check_waitfree(Program *p) {
    size_t n = (size_t)p->instance_count;
    Instance **queue = NULL;
    unsigned *incoming = NULL;
    bool *seen = NULL;
    size_t count = 0;
    for (size_t j = 0; j < n; ++j) {
        Instance *i = p->ordered[j];
        if (!i->function->waitfree && !(i->mock_contract && i->mock_contract->function->waitfree)) continue;
        if (!queue) {
            queue = allocate(n * sizeof(Instance *));
            incoming = allocate(n * sizeof(unsigned));
            seen = allocate(n * sizeof(bool));
        }
        queue[count++] = i;
        seen[i->ordinal] = true;
    }
    if (!count) return;
    for (size_t k = 0; k < count; ++k) {
        Instance *i = queue[k];
        Function *f = i->function;
        size_t pc = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            ++pc;
            if (op->inactive) continue;
            if (op->op != LABEL && op->target && op->direction != ONLY_NEXT &&
                op->target->position <= pc && !op->target->bounded_loop)
                error(op->token, "waitfree requires a static loop bound in '%s'", f->name->text);
            const char *why = unbounded(op);
            if (why) error(op->token, "waitfree cannot bound '%s': %s", f->name->text, why);
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                if (bounded_call(i, op, target)) continue;
                ++incoming[target->ordinal];
                if (seen[target->ordinal]) continue;
                seen[target->ordinal] = true;
                queue[count++] = target;
            }
        }
    }
    size_t ready = 0;
    for (size_t k = 0; k < count; ++k)
        if (!incoming[queue[k]->ordinal]) queue[ready++] = queue[k];
    for (size_t k = 0; k < ready; ++k) {
        Instance *i = queue[k];
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->inactive) continue;
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                if (bounded_call(i, op, target)) continue;
                if (!--incoming[target->ordinal]) queue[ready++] = target;
            }
        }
    }
    if (ready == count) return;
    for (size_t j = 0; j < n; ++j)
        if (incoming[j]) error(p->ordered[j]->function->name, "waitfree requires a static recursion bound");
}
