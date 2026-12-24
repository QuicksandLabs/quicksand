#ifndef QS_CLEANUP_ORDER_H
#define QS_CLEANUP_ORDER_H

#include "runtime.h"

static inline __attribute__((always_inline)) void merge_cleanup_diagnostic(
    Diagnostic *primary, Diagnostic *secondary, const Diagnostic *failure, int status,
    void (*drop)(const ReasonPayload *)) {
    if (primary->tag != PANIC && status == PANIC) {
        bool had_secondary = secondary->tag != 0;
        bool more = failure->more || had_secondary;
        if (had_secondary) drop(&secondary->reason);
        *secondary = *primary;
        secondary->more |= more;
        *primary = *failure;
    } else if (secondary->tag) {
        secondary->more = true;
        drop(&failure->reason);
    } else *secondary = *failure;
}

#endif
