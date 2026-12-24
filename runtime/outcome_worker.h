#ifndef QS_OUTCOME_WORKER_H
#define QS_OUTCOME_WORKER_H

#include "outcome_text.h"
#include "task_reason.h"

/* A worker owns its typed failure until the join that consumes its handle:
 * the parent's frame may be gone or not yet waiting when the worker fails. */
typedef struct {
    const WorkerPlan *plan;
    Allocation *storage; // The task holding this; a thread has a mapping instead.
    uint64_t status;
    unsigned char payload[];
} WorkerOutcome;

void cleanup_entry(State *s, Entry run, Value *value);

static inline uint64_t call_outcome(Entry entry, State *s, Value *results, Value *arguments, unsigned char *payload) {
    return ((TypedTailEntry)(void (*)(void))entry)(s, results, arguments, NULL, payload);
}

static inline bool typed_failure(uint64_t status) {
    return (unsigned)status >= OUTCOME_ERROR_TAG;
}

static inline const unsigned char *outcome_name(const unsigned char *names, unsigned tag) {
    for (unsigned index = tag & OUTCOME_INDEX_MASK; index; --index)
        names += (TEXT_PREFIX + whole_text_length(names) + TEXT_PREFIX) & ~(size_t)(TEXT_PREFIX - 1);
    return names;
}

static inline ReasonPayload worker_failure_name(const WorkerPlan *plan, uint64_t status) {
    unsigned tag = (uint16_t)status;
    const unsigned char *names = (const unsigned char *)(plan + 1);
    if (outcome_tag_family(tag) == PANIC) names += plan->panics;
    return reason_header_payload(outcome_name(names, tag), false);
}

/* A failure nobody receives keeps its type as the secondary cause. */
static inline ReasonPayload discard_outcome(WorkerOutcome *outcome) {
    release_outcome_cells(outcome->payload, outcome_status_owned(outcome->status));
    return worker_failure_name(outcome->plan, outcome->status);
}

/* Where a scope puts the failures of tasks nobody awaited. While the scope is
 * itself unwound there is no payload yet, and a panic stays in its task until
 * the opening frame knows whether it replaced the failure in flight. */
typedef struct {
    const WorkerPlan *plan;
    uint64_t status;
    unsigned char *payload;
    unsigned bytes;
    uint64_t *kept;
} Delivery;

static inline Delivery run_task(State *s, Entry entry, Value *results, Value *arguments, WorkerOutcome *outcome) {
    Delivery to = {0};
    if (!outcome) {
        entry(s, results, arguments);
        return to;
    }
    to = (Delivery){.plan = outcome->plan, .payload = outcome->payload, .bytes = outcome->plan->bytes};
    uint64_t status = call_outcome(entry, s, results, arguments, outcome->payload);
    if (typed_failure(status)) to.status = status;
    return to;
}

static inline WorkerOutcome *failed_outcome(WorkerOutcome *outcome) {
    return outcome && typed_failure(outcome->status) ? outcome : NULL;
}

static inline void superseded_delivery(State *s, Delivery *to) {
    Diagnostic *cause = &s->secondary;
    release_outcome_cells(to->payload, outcome_status_owned(to->status));
    if (cause->tag == ERROR && cause->problem == E_CUSTOM && !cause->reason.address)
        cause->reason = worker_failure_name(to->plan, to->status);
    to->status = OUTCOME_OK_TAG;
}

/* A finished task leaves its handle a typed failure, or nothing. */
static inline int arrive(State *s, uint64_t *handle, Allocation *storage, WorkerOutcome *outcome) {
    WorkerOutcome *failed = failed_outcome(outcome);
    *handle = (uintptr_t)failed;
    if (failed) s->reason = worker_failure_name(failed->plan, failed->status);
    else reclaim(storage);
    return (int)s->tag;
}

/* take ends in arrive. */
static inline void settle(State *s, uint64_t task, Entry take, Delivery *to) {
    Value handle = number(task);
    unsigned pending = s->tag;
    if (pending) cleanup_entry(s, take, &handle);
    else take(s, NULL, &handle);
    bool replaced = pending != PANIC && s->tag == PANIC;
    if (replaced && typed_failure(to->status)) superseded_delivery(s, to);
    WorkerOutcome *outcome = (WorkerOutcome *)(uintptr_t)handle.bits;
    if (!outcome) return;
    if (!pending || (replaced && outcome_tag_family((uint16_t)outcome->status) == PANIC)) {
        if (to->payload) {
            move_bytes(to->payload, outcome->payload, to->bytes);
            to->plan = outcome->plan;
            to->status = outcome->status;
            s->reason = (ReasonPayload){0};
            reclaim(outcome->storage);
            return;
        }
        if (to->kept && s->tag == PANIC) {
            *to->kept = (uintptr_t)outcome;
            return;
        }
    }
    release_outcome_cells(outcome->payload, outcome_status_owned(outcome->status));
    reclaim(outcome->storage);
}

#endif
