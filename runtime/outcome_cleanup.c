#include "outcome_text.h"
#include "task_reason.h"

static inline __attribute__((always_inline)) int superseded(State *s, unsigned tag, const unsigned char *names) {
    for (unsigned index = tag & OUTCOME_INDEX_MASK; index; --index)
        names += (TEXT_PREFIX + whole_text_length(names) + TEXT_PREFIX) & ~(size_t)(TEXT_PREFIX - 1);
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
