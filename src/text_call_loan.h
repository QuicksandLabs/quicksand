#ifndef QS_TEXT_CALL_LOAN_H
#define QS_TEXT_CALL_LOAN_H

#include "compiler.h"

bool typed_argument_flow_candidates(Program *program);

/* A direct borrowed text result has one or more read-only text parameter
 * origins, as established by the frontend. Convert source-parameter bits
 * to flattened ABI-slot bits. Each potential backing owner must remain
 * live; there is no runtime owner selector in the returned span. */
static inline bool text_piece_result_type(Type type) {
    return (type & LIST) && text_view_type(element(type));
}

static inline uint64_t text_call_loan_arguments(const Instance *callee, bool pieces) {
    uint64_t aliases = callee->text_result_aliases;
    Function *fn = callee->function;
    bool view = pieces ? text_piece_result_type(callee->result) :
        string(callee->result) && (callee->result_text_view || text_view_type(callee->result));
    if (!aliases || !view || callee->results != 1 || callee->receiver_result ||
        callee->pointers || callee->resources || callee->needs_cleanup || fn->receiver || fn->captures) return 0;
    uint64_t slots = 0;
    int slot = 0;
    for (int j = 0; j < fn->count; ++j) {
        if (j < 64 && (aliases & (UINT64_C(1) << j))) {
            const Param *param = &fn->params[j];
            if (slot >= 64 || slot >= callee->arguments || !string(callee->args[j]) ||
                param->copy || param->reference || param->rest || param->captured ||
                (callee->text_access && callee->text_access[j] != TEXT_READ)) return 0;
            slots |= UINT64_C(1) << slot;
            aliases &= ~(UINT64_C(1) << j);
        }
        slot += value_slots(callee->args[j]);
    }
    return aliases ? 0 : slots;
}

static inline uint64_t text_result_loan_arguments(const Instance *callee) {
    return text_call_loan_arguments(callee, false);
}

static inline uint64_t text_piece_result_loan_arguments(const Instance *callee) {
    return text_call_loan_arguments(callee, true);
}

static inline bool direct_text_call_loan(Instruction *op) {
    return op->op == INVOKE && op->callee && op->dst && op->a && !op->dispatch &&
           !op->tail && !op->writes_receiver && !op->resource && !op->pins && !inline_call(op);
}

static inline uint64_t text_result_loan_sources(Instruction *op) {
    return direct_text_call_loan(op) ? text_result_loan_arguments(op->callee) : 0;
}

static inline uint64_t text_piece_result_loan_sources(Instruction *op) {
    return direct_text_call_loan(op) ? text_piece_result_loan_arguments(op->callee) : 0;
}

static inline uint64_t any_text_result_loan_sources(Instruction *op) {
    return text_result_loan_sources(op) | text_piece_result_loan_sources(op);
}

static inline bool text_result_loan_has_source(Instruction *op, uint64_t sources, int slot) {
    int index = slot - op->a;
    return index >= 0 && index < 64 && (sources & (UINT64_C(1) << index));
}

#endif
