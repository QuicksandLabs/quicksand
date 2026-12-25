#include "../../runtime/task_reason.h"
#include <assert.h>

static Allocation allocation;
static size_t expected;
static unsigned released;

extern unsigned nondet_unsigned(void);

static void release_text(unsigned char *header) {
    (void)header;
    assert(false);
}

static void release_list(PackedList list) {
    if (list.allocation) {
        assert(list.allocation == &allocation && list.length == expected);
        ++released;
    } else assert(!list.length);
}

int main(void) {
    _Alignas(NativeDiagnosticPlan) unsigned char metadata[sizeof(NativeDiagnosticPlan) +
        sizeof(NativeDiagnosticAlternative) + sizeof(NativeDiagnosticField)] = {0};
    NativeDiagnosticPlan *plan = (NativeDiagnosticPlan *)(void *)metadata;
    *plan = (NativeDiagnosticPlan){.payload_bytes = sizeof(PackedList), .count = 1};
    size_t offset = sizeof(*plan) + sizeof(NativeDiagnosticAlternative);
    plan->alternatives[0] = (NativeDiagnosticAlternative){
        .payload_type = 256, .tag = OUTCOME_ERROR_TAG, .fields = 1,
        .fields_offset = (uint32_t)offset, .plan_offset = sizeof(*plan), .payload_bytes = sizeof(PackedList)
    };
    NativeDiagnosticField *field = (NativeDiagnosticField *)(void *)(metadata + offset);
    *field = (NativeDiagnosticField){.offset = 0, .type = LIST | I32, .drop_kind = NATIVE_DIAGNOSTIC_DROP_LIST};
    struct OutcomePacket {
        const NativeDiagnosticAlternative *alternative;
        PackedList value;
    } packet = {0};
    _Static_assert(offsetof(struct OutcomePacket, value) == sizeof(NativeDiagnosticPacket), "native packet layout");
    expected = nondet_unsigned();
    PackedList list = {.allocation = &allocation, .length = expected};
    packet.value = list;
    ReasonPayload reason = reason_native_payload(plan, OUTCOME_ERROR_TAG, (unsigned char *)(void *)&packet);
    PackedList moved = {0}, empty = list;
    assert(take_native_outcome_list_field(reason, 0, &moved));
    assert(moved.allocation == &allocation && moved.length == expected);
    assert(take_native_outcome_list_field(reason, 0, &empty));
    assert(!empty.allocation && !empty.length);
    assert(!take_native_outcome_list_field(reason, 1, &empty));
    drop_native_outcome_fields(reason, release_text, release_list);
    assert(!released);
    release_list(moved);
    assert(released == 1);

    // The statically borrowed alternative contains the same native
    // allocation/count, but its descriptor has no destruction duty.
    // Its local catch forms a data span, not an owning take.
    field->drop_kind = NATIVE_DIAGNOSTIC_DROP_NONE;
    packet.value = list;
    reason = reason_native_payload(plan, OUTCOME_ERROR_TAG, (unsigned char *)(void *)&packet);
    PackedList observed = native_outcome_list_field((const NativeDiagnosticPacket *)(const void *)&packet, 0);
    assert(observed.allocation == list.allocation && observed.length == list.length);
    drop_native_outcome_fields(reason, release_text, release_list);
    assert(released == 1);
    assert(list.allocation == &allocation && list.length == expected);
    release_list(list);
    assert(released == 2);
}
