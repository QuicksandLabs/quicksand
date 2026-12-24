#ifndef QS_CLEANUP_ORDER_H
#define QS_CLEANUP_ORDER_H

#include "runtime.h"

static inline bool merge_cleanup_diagnostic(Diagnostic *primary, Diagnostic *secondary, Diagnostic failure,
                                             int status, ReasonPayload *discarded) {
    if (primary->tag != PANIC && status == PANIC) {
        Diagnostic cause = *primary;
        *primary = failure;
        bool had_secondary = secondary->tag != 0;
        cause.more |= failure.more || had_secondary;
        *discarded = secondary->reason;
        *secondary = cause;
        return had_secondary;
    }
    if (secondary->tag) {
        secondary->more = true;
        *discarded = failure.reason;
        return true;
    }
    *secondary = failure;
    return false;
}

#endif
