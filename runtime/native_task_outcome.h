#ifndef QS_NATIVE_TASK_OUTCOME_H
#define QS_NATIVE_TASK_OUTCOME_H

#include "task_reason.h"
#include "outcome_entry.h"

static inline size_t diagnostic_stride(size_t bytes) {
    return ((size_t)bytes + WHOLE_SLOT_SIZE - 1u) & ~(size_t)(WHOLE_SLOT_SIZE - 1u);
}

static inline size_t task_primary_bytes(const NativeDiagnosticPlan *plan) {
    size_t bytes = diagnostic_stride(native_diagnostic_bytes(plan->payload_bytes));
    return bytes < plan->secondary_bytes ? plan->secondary_bytes : bytes;
}

static inline size_t task_native_bytes(const NativeDiagnosticPlan *plan) {
    return plan ? task_primary_bytes(plan) + diagnostic_stride(plan->secondary_bytes) +
                  4 * diagnostic_stride(plan->scope_bytes) : 0;
}

static inline bool native_header_success(const NativeDiagnosticPlan *plan) {
    unsigned kind=plan->success_drop_kind;
    return list_depth(plan->success_type)==1 && string(element(plan->success_type)) && !text_view_type(element(plan->success_type)) && (kind==NATIVE_DIAGNOSTIC_DROP_LIST ||
        kind==NATIVE_DIAGNOSTIC_DROP_HEADER_LIST ||
        (kind>=NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE && kind<NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_END));
}

static inline TaskResultTransfer native_worker_transfer(const NativeDiagnosticPlan *plan) {
    if (!plan) return NULL;
    switch (plan->success_drop_kind) {
    case NATIVE_DIAGNOSTIC_DROP_NONE: return NULL;
    case NATIVE_DIAGNOSTIC_DROP_TEXT: return rt_task_transfer_unique_text;
    case NATIVE_DIAGNOSTIC_DROP_LIST: return rt_thread_transfer_unique_list;
    default: __builtin_trap();
    }
}

static inline __attribute__((always_inline)) bool native_task_plan_valid(const NativeDiagnosticPlan *plan, unsigned results) {
    if (!plan) return false;
    if (plan->success_drop_kind == NATIVE_DIAGNOSTIC_DROP_LIST)
        return !plan->register_result && results == 2 && (plan->success_type & LIST);
    if (!plan->register_result) return true;
    Type type = plan->success_type;
    return plan->payload_bytes <= WHOLE_SLOT_SIZE &&
           results == (type == VOID || type == NEVER ? 0u : 1u) &&
           (integer(type) || floating(type) || unqualified(type) == BOOL || type == VOID || type == NEVER);
}

static inline void call_native_task_outcome(State *s, const NativeDiagnosticPlan *plan, uintptr_t entry,
                                            const uint64_t *args, uint64_t *out, unsigned char *packet) {
    unsigned char *payload = packet + sizeof(NativeDiagnosticPacket);
    size_t primary_bytes = task_primary_bytes(plan);
    unsigned char *secondary = packet + primary_bytes;
    NativeDiagnosticTarget target = {packet, secondary, primary_bytes, plan->secondary_bytes};
    NativeOutcomePair result = {0};
    if (plan->register_result) {
        result = ((NativeDiagnosticRegisterEntry)entry)(s, out, args, 0, payload, &target);
    } else {
        result.tag = ((NativeDiagnosticIndirectEntry)entry)(s, out, args, 0, payload, &target);
    }
    if (result.tag >= OUTCOME_ERROR_TAG) {
        const NativeDiagnosticAlternative *item = native_outcome_alternative(plan, (unsigned)result.tag);
        if (!item) { failure(s, E_DENIED); return; }
        if (plan->register_result) __builtin_memcpy(payload, &result.payload, item->payload_bytes);
        s->tag = outcome_tag_family(item->tag);
        s->problem = s->tag == PANIC ? P_CUSTOM : E_CUSTOM;
        return_native_reason(&s->reason, plan, item->tag, packet);
    } else if (!result.tag && !s->tag && plan->register_result &&
               plan->success_type != VOID && plan->success_type != NEVER) {
        *out = scalar_cell_bits((const unsigned char *)&result.payload, plan->success_type);
    }
}

#endif
