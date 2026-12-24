#include "../../runtime/task_reason.h"
#include "../../runtime/header_list.c"
#include <assert.h>

static _Alignas(uintptr_t) unsigned char outer_storage[sizeof(Allocation) + 2 * sizeof(HeaderCell)];
static _Alignas(uintptr_t) unsigned char headers[2][TEXT_PREFIX + 8];
static unsigned outer_drops, text_drops[2];
#ifndef HEADER_OUTCOME_MODE
#define HEADER_OUTCOME_MODE 0
#endif

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    assert(list.allocation == (Allocation *)(void *)outer_storage && !outer_drops);
    ++outer_drops;
}

void release_unique_whole_text(unsigned char *header) {
    if (!header) return;
    unsigned id = header == headers[0] ? 0 : 1;
    assert(header == headers[id] && !text_drops[id]);
    ++text_drops[id];
}

static void wrong_text(unsigned char *header) { (void)header; assert(false); }
static void wrong_nested(PackedList list) { (void)list; assert(false); }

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
    *field = (NativeDiagnosticField){.offset = 0, .type = LIST | STR,
        .drop_kind = HEADER_OUTCOME_MODE == 2 ? NATIVE_DIAGNOSTIC_DROP_LIST : NATIVE_DIAGNOSTIC_DROP_HEADER_LIST};
    struct OutcomePacket {
        const NativeDiagnosticAlternative *alternative;
        PackedList value;
    } packet = {0};
    _Static_assert(offsetof(struct OutcomePacket, value) == sizeof(NativeDiagnosticPacket), "native packet layout");
    PackedList outer = {.allocation = (Allocation *)(void *)outer_storage, .length = 2};
    for (unsigned j = 0; j < 2; ++j) header_cells(outer)[j] = headers[j];
    packet.value = outer;
    ReasonPayload reason = reason_native_payload(plan, OUTCOME_ERROR_TAG, (unsigned char *)(void *)&packet);
    #if HEADER_OUTCOME_MODE == 1
    PackedList moved = {0};
    assert(take_native_outcome_list_field(reason, 0, &moved));
    assert(moved.allocation == outer.allocation && moved.length == outer.length);
    drop_native_outcome_fields_ex(reason, wrong_text, release_unique_packed, wrong_nested, release_unique_header_list);
    assert(!outer_drops && !text_drops[0] && !text_drops[1]);
    rt_drop_header_list(&moved);
    assert(!moved.allocation && !moved.length);
    #else
    drop_native_outcome_fields_ex(reason, wrong_text, release_unique_packed, wrong_nested, release_unique_header_list);
    #endif
    assert(outer_drops == 1);
    assert(text_drops[0] == (HEADER_OUTCOME_MODE != 2) && text_drops[1] == (HEADER_OUTCOME_MODE != 2));
}
