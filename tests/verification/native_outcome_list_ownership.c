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
    _Alignas(NativeDiagnosticPacket) unsigned char storage[sizeof(NativeDiagnosticPacket) + sizeof(PackedList)] = {0};
    NativeDiagnosticPacket *packet = (NativeDiagnosticPacket *)(void *)storage;
    expected = nondet_unsigned();
    PackedList list = {.allocation = &allocation, .length = expected};
    __builtin_memcpy(packet->data, &list, sizeof(list));
    ReasonPayload reason = reason_native_payload(plan, OUTCOME_ERROR_TAG, storage);
    PackedList moved = {0}, empty = list;
    assert(take_native_outcome_field(reason, 0, &moved, sizeof(moved)));
    assert(moved.allocation == &allocation && moved.length == expected);
    assert(take_native_outcome_field(reason, 0, &empty, sizeof(empty)));
    assert(!empty.allocation && !empty.length);
    assert(!take_native_outcome_field(reason, 1, &empty, sizeof(empty)));
    drop_native_outcome_fields(reason, release_text, release_list);
    assert(!released);
    release_list(moved);
    assert(released == 1);
}
