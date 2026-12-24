#ifndef QS_INSTRUCTION_SLOTS_H
#define QS_INSTRUCTION_SLOTS_H

#include "rows.h"
#include "native_ops.h"

static inline int instruction_output_slots(Instruction *op) {
    if (op->op == CATCH && typed_outcome_payload(op) && op->dst) return value_slots(typed_outcome_payload(op));
    if (op->op == INVOKE || thread_edge(op)) return call_outputs(op);
    if (op->op == COPY || op->op == OPEN_VIEW) return value_slots(op->imm);
    if (row_operation(op)) return row_slots(op, 0);
    if (vector_op(op)) return vector_slots(op, 0);
    if (op->op == DB_READ || op->op == DB_OPEN) return (int)op->imm;
    if (op->op == POINTER_VIEW) return op->native_cell ? 1 : projected_slots(op->imm);
    if (op->op == OPEN_NODES || op->op == CLOSE_NODES || op->op == TRIAL) return 2;
    return 1;
}

static inline int instruction_input_slots(Instruction *op) {
    if (op->op == FAIL && typed_outcome_payload(op)) return value_slots(typed_outcome_payload(op));
    if (op->op == INVOKE || thread_edge(op)) return call_inputs(op);
    if (op->op == COPY || op->op == FINISH || op->op == BORROW_VIEW || op->op == ACQUIRE || op->op == POINTER_ADDRESS)
        return value_slots(op->imm);
    if (row_operation(op)) return row_slots(op, 1);
    if (vector_op(op)) return vector_slots(op, 1);
    if (op->op == STACK_ARGS) return stack_slots(op);
    if (op->op == VIEW_LIST || op->op == COV_SAMPLE) return (int)op->imm;
    if (op->op == TEXT_JOIN || op->op == TEXT_FORMAT) return (int)(op->imm & TEXT_PARTS);
    if (op->op == ARRAY_STORAGE && array_mode(op->imm) == ARRAY_VALUES) return (int)(op->imm >> 32);
    if (op->op == NODE_NEW) return 2;
    return 1;
}

#endif
