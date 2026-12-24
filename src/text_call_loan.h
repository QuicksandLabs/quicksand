#ifndef QS_TEXT_CALL_LOAN_H
#define QS_TEXT_CALL_LOAN_H

#include "compiler.h"

bool borrowed_text_result_candidates(Program *program);

/* A direct borrowed text result can be tied to a single read-only text
 * parameter. The bitmask is the frontend's actual returned-view origin,
 * not a guess based on the function's parameter and result types. This
 * identifies a loan; the caller must still prove that origin remains live. */
static inline int text_result_loan_argument(const Instance *callee) {
    uint64_t aliases = callee->text_result_aliases;
    Function *fn = callee->function;
    if (!aliases || (aliases & (aliases - 1)) || !string(callee->result) ||
        !(callee->result_text_view || text_view_type(callee->result)) ||
        callee->results != 1 || callee->receiver_result || callee->pointers ||
        callee->resources || callee->needs_cleanup || fn->receiver || fn->captures)
        return 0;
    unsigned index = (unsigned)__builtin_ctzll(aliases);
    if (index >= (unsigned)fn->count || !string(callee->args[index])) return 0;
    const Param *param = &fn->params[index];
    if (param->copy || param->reference || param->rest || param->captured ||
        (callee->text_access && callee->text_access[index] != TEXT_READ)) return 0;
    int slot = 1;
    for (unsigned j = 0; j < index; ++j) slot += value_slots(callee->args[j]);
    return slot <= callee->arguments ? slot : 0;
}

static inline int text_result_loan_source(Instruction *op) {
    if (op->op != INVOKE || !op->callee || !op->dst || !op->a || op->dispatch ||
        op->tail || op->writes_receiver || op->resource || op->pins || inline_call(op)) return 0;
    int argument = text_result_loan_argument(op->callee);
    return argument ? op->a + argument - 1 : 0;
}

#endif
