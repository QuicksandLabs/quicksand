#ifndef QS_RUNTIME_SPECIALIZATION_H
#define QS_RUNTIME_SPECIALIZATION_H

#include <stdbool.h>

// The only native custom-text producers are the three failure entries.
// External or controlled images may have other sources of runtime state.
static inline bool runtime_reason_codes_only(bool outside_state, bool generic, bool static_header, bool owned_header) {
    return !outside_state && !generic && !static_header && !owned_header;
}

static inline bool runtime_reason_headers_only(bool outside_state, bool generic) {
    return !outside_state && !generic;
}

static inline bool runtime_reason_static_headers_only(bool outside_state, bool generic, bool owned_header) {
    return runtime_reason_headers_only(outside_state,generic) && !owned_header;
}

#endif
