#ifndef QS_TASK_REASON_H
#define QS_TASK_REASON_H

#include "runtime.h"

static inline bool capture_reason_header(unsigned problem, Value reason, const unsigned char **header) {
    *header = NULL;
    if (reason.owner) return false;
    if (!custom_reason(problem)) return true;
    if (reason.bits < TEXT_PREFIX || reason.length < 0 || reason.stride != 1) return false;
    const unsigned char *base = data(reason) - TEXT_PREFIX;
    if (whole_text_length(base) != (size_t)reason.length) return false;
    *header = base;
    return true;
}

static inline Value reason_header_value(const unsigned char *header) {
    return header ? bytes(header + TEXT_PREFIX, (int64_t)whole_text_length(header)) : (Value){0};
}

/* The compiler only selects this for an allocation-backed whole byte string. */
static inline Value reason_owned_header_value(const unsigned char *header) {
    Value reason = reason_header_value(header);
    reason.owner = whole_text_owner(header);
    return reason;
}

#endif
