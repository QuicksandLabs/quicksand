#include "outcome_worker.h"

static inline __attribute__((always_inline)) int superseded(State *s, unsigned tag, const unsigned char *names) {
    names = outcome_name(names, tag);
    Diagnostic *cause = &s->secondary;
    if (cause->tag == ERROR && cause->problem == E_CUSTOM && !cause->reason.address)
        cause->reason = reason_header_payload(names, false);
    return (int)s->tag;
}

int rt_outcome_superseded(State *s, uint16_t *status, unsigned tag, const unsigned char *names) {
    *status = OUTCOME_OK_TAG;
    return superseded(s, tag, names);
}

int rt_outcome_superseded_owner(State *s, uint64_t *status, unsigned tag, const unsigned char *names) {
    rt_outcome_release(status);
    return superseded(s, tag, names);
}

/* Unwinding a scheduler left a panicking task in its handle. The type's name
 * is the pending reason only if that panic replaced the failure in flight. */
uint64_t rt_scheduler_failure(State *s, uint64_t *handle, unsigned bytes, unsigned char *payload) {
    WorkerOutcome *outcome = (WorkerOutcome *)(uintptr_t)*handle;
    *handle = 0;
    if (!outcome) return s->tag;
    uint64_t status = outcome->status;
    if (s->tag == PANIC && s->reason.address == worker_failure_name(outcome->plan, status).address) {
        s->reason = (ReasonPayload){0};
        move_bytes(payload, outcome->payload, bytes);
    } else {
        release_outcome_cells(outcome->payload, outcome_status_owned(status));
        status = s->tag;
    }
    reclaim(outcome->storage);
    return status;
}
