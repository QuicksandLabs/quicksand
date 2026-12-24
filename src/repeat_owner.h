#ifndef QS_REPEAT_OWNER_H
#define QS_REPEAT_OWNER_H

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

#endif
