#ifndef QS_NATIVE_OUTCOME_H
#define QS_NATIVE_OUTCOME_H

#include "outcome_layout.h"

typedef struct {
    uint32_t offset, name_offset;
    uint16_t name_length;
    uint8_t type, drop_kind;
} NativeDiagnosticField;

enum { NATIVE_DIAGNOSTIC_DROP_NONE, NATIVE_DIAGNOSTIC_DROP_TEXT, NATIVE_DIAGNOSTIC_DROP_LIST, NATIVE_DIAGNOSTIC_DROP_NESTED_LIST, NATIVE_DIAGNOSTIC_DROP_HEADER_LIST, NATIVE_DIAGNOSTIC_DROP_HEADER_ROWS,
       NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE = 64, NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_END = 128 };

typedef struct {
    uint32_t name_offset, name_length, fields_offset, payload_bytes, plan_offset;
    Type payload_type;
    uint16_t tag, fields;
} NativeDiagnosticAlternative;

typedef struct NativeDiagnosticPlan {
    uint32_t payload_bytes;
    union { uint32_t stack_extra; uint32_t physical_variant; }; /* entry vs construction plan */
    uint32_t secondary_bytes, scope_bytes;
    Type success_type;
    uint16_t count;
    bool register_result;
    uint8_t success_drop_kind; /* static destruction for the success alternative */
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

static inline bool native_cleanup_frame_layout(size_t frame, size_t stride, unsigned *base, unsigned *end) {
    if (frame > MAX_STACK || stride < sizeof(NativeDiagnosticPacket) || stride > MAX_STACK / 2) return false;
    size_t offset = (frame + 15u) & ~(size_t)15u;
    size_t bytes = 2 * stride;
    if (bytes > MAX_STACK || offset > MAX_STACK - bytes) return false;
    *base = (unsigned)offset;
    *end = (unsigned)(offset + bytes);
    return true;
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
