#ifndef QS_NATIVE_OUTCOME_H
#define QS_NATIVE_OUTCOME_H

#include "outcome_layout.h"

typedef struct {
    uint32_t offset, name_offset;
    uint16_t name_length;
    uint8_t type, drop_kind;
} NativeDiagnosticField;

enum { NATIVE_DIAGNOSTIC_DROP_NONE, NATIVE_DIAGNOSTIC_DROP_TEXT };

typedef struct {
    uint32_t name_offset, name_length, fields_offset, payload_bytes, plan_offset;
    Type payload_type;
    uint16_t tag, fields;
} NativeDiagnosticAlternative;

typedef struct NativeDiagnosticPlan {
    uint32_t payload_bytes, stack_extra, secondary_bytes, scope_bytes;
    Type success_type;
    uint16_t count;
    bool register_result;
    NativeDiagnosticAlternative alternatives[];
} NativeDiagnosticPlan;

_Static_assert(sizeof(NativeDiagnosticPlan) == offsetof(NativeDiagnosticPlan, alternatives), "native diagnostic row alignment");

typedef struct {
    const NativeDiagnosticAlternative *alternative;
    unsigned char data[];
} NativeDiagnosticPacket;

_Static_assert(sizeof(NativeDiagnosticPacket) == WHOLE_SLOT_SIZE, "typed diagnostic packet prefix");

static inline const NativeDiagnosticPlan *native_diagnostic_plan(const NativeDiagnosticAlternative *item) {
    return (const NativeDiagnosticPlan *)(const void *)((const unsigned char *)item - item->plan_offset);
}

static inline size_t native_diagnostic_bytes(uint32_t payload_bytes) {
    return sizeof(NativeDiagnosticPacket) + (size_t)payload_bytes;
}

static inline const NativeDiagnosticAlternative *native_outcome_alternative(const NativeDiagnosticPlan *plan, unsigned tag) {
    for (unsigned j = 0; j < plan->count; ++j) {
        const NativeDiagnosticAlternative *item = plan->alternatives + j;
        if (item->tag == tag && item->payload_bytes <= plan->payload_bytes && item->payload_type >= 256)
            return item;
    }
    return NULL;
}

#endif
