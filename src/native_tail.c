#include "check.h"

void tail_position(Check *s, Node *n) {
    Function *f = s->instance->function;
    if (s->handler || s->handled || s->guards)
        error(n->token, "become is not in tail position inside a protected scope");
    if (updates_receiver(f) || named_result(f))
        error(n->token, "become cannot bypass receiver or named result completion");
    if (f->inlining == INLINE_CALL) error(n->token, "become cannot leave an inline function");
    for (Node *clause = f->contracts; clause; clause = clause->next) {
        if (is(clause->token, "ensures"))
            error(n->token, "become is not in tail position before a postcondition");
    }
}

void tail_transfer(Check *s, Node *n, Ref result) {
    Instance *source = s->instance;
    Instruction *op = source->last;
    if (!op || op->op != INVOKE || op->dispatch || op->target || n->a->token != op->token ||
        op->dst != result.slot || op->imm != result.type)
        error(n->token, "become requires a direct call in tail position");
    Instance *target = op->callee;
    if (source != target && s->program->arch != ARCH_AMD64 && (typed_outcome_body(source) || typed_outcome_return(target)))
        unsupported(n->token, "typed outcome in a tail transfer");
    Function *f = target->function;
    if (f->inlining == INLINE_CALL) error(n->token, "become cannot call an inline target");
    if (linear(result.type)) error(n->token, "become cannot return a linear value");
    for (int j = 0; j < f->count; ++j) {
        Type type = target->args[j];
        Record *r = record(type);
        if (type == ATOMIC_REF || linear(type) || view_list(type) || (r && (r->view_of || r->capability)))
            error(n->token, "become cannot forward linear or borrowed arguments");
        if (f->params[j].rest) error(n->token, "become cannot forward a variadic argument pack");
    }
    Function *caller = source->function;
    if (target == source) {
        source->tail_loop = true;
        source->repeated_arrays = true;
        op->tail = TAIL_LOOP;
    } else {
        if (caller->stack || caller->heap || caller->recursion)
            error(n->token, "become cannot bypass a per-call resource limit");
        unsigned count = (unsigned)target->arguments + 1;
        if (source->tail_slots < count) source->tail_slots = (uint16_t)count;
        op->tail = TAIL_CALL;
    }
}
