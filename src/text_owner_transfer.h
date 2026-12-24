#ifndef QS_TEXT_OWNER_TRANSFER_H
#define QS_TEXT_OWNER_TRANSFER_H

#include "compiler.h"
#include "text_repeat_layout.h"

/* The compiler already placed destruction at this exact successful
 * fallthrough. A fallible repeat must leave the source untouched on failure.
 * The emitter may fuse the destruction only when both homes are unique. */
static inline bool repeat_last_use_shape(const Instruction *op) {
    const Instruction *drop = op->next;
    return op->op == TEXT_REPEAT && (op->imm & REPEAT_OWNED_SOURCE) &&
           op->a && op->a != op->dst && !op->native && drop &&
           drop->op == DROP && drop->dst == op->a && op->profile == drop->profile &&
           !drop->target && !drop->reasons && !op->inactive && !drop->inactive &&
           !op->pins && !drop->pins && !op->resource && !drop->resource;
}

/* Validation does not change the bytes. Publish a move only after the
 * check succeeds; before that, the actual source still owns its storage.
 * The matching compiler-generated DROP is on the successful edge. */
static inline bool validation_last_use_shape(Instruction *op) {
    const Instruction *drop = op->next;
    return text_kernel(op) == TEXT_VALIDATE && op->a && op->dst &&
           op->a != op->dst && !op->b && !op->c && !op->native &&
           owned_type((Type)(op->imm >> 8)) && drop &&
           drop->op == DROP && drop->dst == op->a && op->profile == drop->profile &&
           !drop->target && !drop->reasons && !op->inactive && !drop->inactive &&
           !op->pins && !drop->pins && !op->resource && !drop->resource;
}

#endif
