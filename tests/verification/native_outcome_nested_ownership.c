#include "../../runtime/task_reason.h"
#include "../../runtime/nested_list.c"
#include <assert.h>

static _Alignas(uintptr_t) unsigned char outer_storage[sizeof(Allocation) + 2 * sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char inner_storage[2][sizeof(Allocation) + 8];
static unsigned outer_drops, inner_drops[2];
#ifndef NESTED_OUTCOME_TAKE
#define NESTED_OUTCOME_TAKE 0
#endif

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    if (list.allocation == (Allocation *)(void *)outer_storage) {
        assert(!outer_drops);
        ++outer_drops;
    } else {
        unsigned id = list.allocation == (Allocation *)(void *)inner_storage[0] ? 0 : 1;
        assert(list.allocation == (Allocation *)(void *)inner_storage[id] && !inner_drops[id]);
        ++inner_drops[id];
    }
}

static void wrong_text(unsigned char *header) { (void)header; assert(false); }
static void wrong_scalar(PackedList list) { (void)list; assert(false); }

int main(void) {
    _Alignas(NativeDiagnosticPlan) unsigned char metadata[sizeof(NativeDiagnosticPlan) +
        sizeof(NativeDiagnosticAlternative) + sizeof(NativeDiagnosticField)] = {0};
    NativeDiagnosticPlan *plan = (NativeDiagnosticPlan *)(void *)metadata;
    *plan = (NativeDiagnosticPlan){.payload_bytes = sizeof(PackedList), .count = 1};
    unsigned offset = sizeof(*plan) + sizeof(NativeDiagnosticAlternative);
    plan->alternatives[0] = (NativeDiagnosticAlternative){
        .payload_type = 256, .tag = OUTCOME_ERROR_TAG, .fields = 1,
        .fields_offset = offset, .plan_offset = sizeof(*plan), .payload_bytes = sizeof(PackedList)
    };
    NativeDiagnosticField *field = (NativeDiagnosticField *)(void *)(metadata + offset);
    *field = (NativeDiagnosticField){.offset = 0, .type = LIST | I32, .drop_kind = NATIVE_DIAGNOSTIC_DROP_NESTED_LIST};
    struct OutcomePacket {
        const NativeDiagnosticAlternative *alternative;
        PackedList value;
    } packet = {0};
    _Static_assert(offsetof(struct OutcomePacket, value) == sizeof(NativeDiagnosticPacket), "native packet layout");
    PackedList outer = {.allocation = (Allocation *)(void *)outer_storage, .length = 2};
    for (unsigned j = 0; j < 2; ++j) {
        nested_cells(outer)[j] = (NestedCell){.allocation = (Allocation *)(void *)inner_storage[j],
                                             .length = j + 1};
    }
    packet.value = outer;
    ReasonPayload reason = reason_native_payload(plan, OUTCOME_ERROR_TAG, (unsigned char *)(void *)&packet);
    #if NESTED_OUTCOME_TAKE
    {
        PackedList moved = {0};
        assert(take_native_outcome_list_field(reason, 0, &moved));
        assert(moved.allocation == outer.allocation && moved.length == outer.length);
        drop_native_outcome_fields_ex(reason, wrong_text, wrong_scalar, release_unique_nested_list, NULL);
        assert(!outer_drops && !inner_drops[0] && !inner_drops[1]);
        rt_drop_nested_list(&moved);
        assert(!moved.allocation && !moved.length);
    }
    #else
    drop_native_outcome_fields_ex(reason, wrong_text, wrong_scalar, release_unique_nested_list, NULL);
    #endif
    assert(outer_drops == 1 && inner_drops[0] == 1 && inner_drops[1] == 1);
}
