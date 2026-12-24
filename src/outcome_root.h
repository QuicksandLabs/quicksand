#ifndef QS_OUTCOME_ROOT_H
#define QS_OUTCOME_ROOT_H

#include "outcome_layout.h"

/* Static, root-only diagnostic metadata. No descriptor is attached to a
 * payload while it propagates through native calls. Only the selected
 * alternative's qualified type and displayable field names are visited. */
typedef struct {
    uint32_t offset, name_offset;
    uint16_t name_length;
    uint8_t type;
} NativeRootField;

typedef struct {
    uint32_t name_offset, name_length, fields_offset;
    uint16_t tag, fields;
} NativeRootAlternative;

typedef struct {
    uint32_t payload_bytes, stack_extra, name_offset, name_length;
    uint16_t count;
    bool register_result;
    NativeRootAlternative alternatives[];
} NativeRootPlan;

_Static_assert(sizeof(NativeRootPlan) == offsetof(NativeRootPlan, alternatives), "root diagnostic row alignment");

#endif
