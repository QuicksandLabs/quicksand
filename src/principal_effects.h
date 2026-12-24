#ifndef QS_PRINCIPAL_EFFECTS_H
#define QS_PRINCIPAL_EFFECTS_H

#include <stdint.h>

/* Where a row's failures are met. Known, deferred and hidden ones are met by
 * the code around the call: established, left to later proofs, or unresolved.
 * What a task fails with is met where its scheduler's scope ends, for certain
 * or only when some failure abandons the task's handle. */
typedef struct { uint32_t known, deferred, hidden, left, maybe_left; } PrincipalReasons;

typedef enum {
    ROUTE_CALL,
    ROUTE_ABANDON,     // a task nobody awaits
    ROUTE_HOLD,        // a task with a handle
    ROUTE_REPORT,      // the end of a task or of a scheduler's scope
    ROUTE_MAY_REPORT   // a scope that might end elsewhere, or only by failing
} PrincipalRoute;

static inline uint32_t principal_forward_reasons(uint32_t reasons, uint32_t handled,
                                                 uint32_t replaced, uint32_t replacement) {
    return (reasons & ~handled) | ((reasons & replaced) ? replacement : 0);
}

static inline PrincipalReasons principal_handle(PrincipalReasons r, uint32_t handled,
                                                uint32_t replaced, uint32_t replacement) {
    r.known = principal_forward_reasons(r.known, handled, replaced, replacement);
    r.deferred = principal_forward_reasons(r.deferred, handled, replaced, replacement);
    r.hidden = principal_forward_reasons(r.hidden, handled, replaced, replacement);
    return r;
}

static inline PrincipalReasons principal_route(PrincipalReasons r, PrincipalRoute route) {
    uint32_t tasks = r.left | r.maybe_left;
    switch (route) {
    case ROUTE_CALL: break;
    case ROUTE_ABANDON:
        return (PrincipalReasons){.left = r.known | r.deferred | r.left, .maybe_left = r.hidden | r.maybe_left};
    case ROUTE_HOLD:
        return (PrincipalReasons){.left = r.left, .maybe_left = r.known | r.deferred | r.hidden | r.maybe_left};
    case ROUTE_REPORT:
        return (PrincipalReasons){.known = r.known, .deferred = r.deferred | r.left, .hidden = r.hidden | r.maybe_left};
    case ROUTE_MAY_REPORT:
        return (PrincipalReasons){.known = r.known, .deferred = r.deferred, .hidden = r.hidden | tasks, .maybe_left = tasks};
    }
    return r;
}

static inline uint32_t principal_any(PrincipalReasons r) {
    return r.known | r.deferred | r.hidden | r.left | r.maybe_left;
}

static inline int principal_merge(PrincipalReasons *into, PrincipalReasons from) {
    PrincipalReasons before = *into;
    into->known |= from.known;
    into->deferred |= from.deferred;
    into->hidden |= from.hidden;
    into->left |= from.left;
    into->maybe_left |= from.maybe_left;
    return into->known != before.known || into->deferred != before.deferred || into->hidden != before.hidden ||
           into->left != before.left || into->maybe_left != before.maybe_left;
}

#endif
