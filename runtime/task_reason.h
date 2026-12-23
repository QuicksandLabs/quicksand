#ifndef QS_TASK_REASON_H
#define QS_TASK_REASON_H

#include "runtime.h"

static inline ReasonPayload reason_header_payload(const unsigned char *header, bool owned) {
    return (ReasonPayload){.address = header, .count_or_owned = header && owned};
}

static inline ReasonPayload move_reason_header(unsigned char **slot) {
    unsigned char *header = *slot;
    *slot = NULL;
    return reason_header_payload(header, true);
}

static inline bool reason_payload_from_value(Value value, ReasonPayload *out) {
    if (value.length < 0 || value.length > MAX_LENGTH ||
        (value.stride != 1 && (value.stride || value.length))) return false;
    *out = (ReasonPayload){data(value), value.owner, (uint32_t)value.length, true};
    return true;
}

static inline Allocation *reason_payload_owner(const ReasonPayload *reason) {
    if (reason->span) return reason->view_owner;
    return reason->count_or_owned ? whole_text_owner(reason->address) : NULL;
}

static inline bool reason_payload_owns(const ReasonPayload *reason) {
    return reason->view_owner || (!reason->span && reason->count_or_owned);
}

/* Convert only at the remaining legacy catch/report ABI boundary. */
static inline Value reason_payload_value(const ReasonPayload *reason) {
    if (reason->span)
        return (Value){.bits = (uintptr_t)reason->address, .owner = reason->view_owner,
                       .length = reason->count_or_owned, .stride = 1};
    const unsigned char *header = reason->address;
    if (!header) return (Value){0};
    Value result = bytes(header + TEXT_PREFIX, (int64_t)whole_text_length(header));
    result.owner = reason_payload_owner(reason);
    return result;
}

static inline bool capture_reason_header(unsigned problem, ReasonPayload reason, const unsigned char **header) {
    *header = NULL;
    if (reason_payload_owns(&reason)) return false;
    if (!custom_reason(problem)) return true;
    if (!reason.span) {
        *header = reason.address;
        return true;
    }
    // A legacy emitter can still produce a whole static text as a view.
    // The compiler has proved this worker's custom reasons originate in
    // literal headers before admitting the native header-only task layout.
    if ((uintptr_t)reason.address < TEXT_PREFIX) return false;
    const unsigned char *base = reason.address - TEXT_PREFIX;
    if (whole_text_length(base) != reason.count_or_owned) return false;
    *header = base;
    return true;
}

#endif
