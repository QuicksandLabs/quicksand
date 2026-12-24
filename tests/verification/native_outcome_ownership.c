#include "../../runtime/task_reason.h"
#include <assert.h>

extern bool nondet_bool(void);

static unsigned char a[8], b[8], immortal[8];
static unsigned released_a, released_b, replaced;

static void release_text(unsigned char *header) {
    if (header == a) ++released_a;
    else if (header == b) ++released_b;
    else assert(header == NULL);
}

static void release_list(PackedList list) {
    (void)list;
    assert(false);
}

void rt_release_reason_payload(const ReasonPayload *reason) {
    (void)reason;
    ++replaced;
}

int main(void) {
    _Alignas(NativeDiagnosticPlan) unsigned char metadata[sizeof(NativeDiagnosticPlan) +
        sizeof(NativeDiagnosticAlternative) + 4 * sizeof(NativeDiagnosticField)] = {0};
    NativeDiagnosticPlan *plan = (NativeDiagnosticPlan *)(void *)metadata;
    *plan = (NativeDiagnosticPlan){.payload_bytes = 32, .count = 1};
    size_t offset = sizeof(*plan) + sizeof(NativeDiagnosticAlternative);
    plan->alternatives[0] = (NativeDiagnosticAlternative){
        .payload_type = 256, .tag = OUTCOME_ERROR_TAG, .fields = 4,
        .fields_offset = (uint32_t)offset, .plan_offset = sizeof(*plan), .payload_bytes = 32
    };
    NativeDiagnosticField *fields = (NativeDiagnosticField *)(void *)(metadata + offset);
    fields[0] = (NativeDiagnosticField){.offset=0, .name_length=7, .type=STR, .drop_kind=NATIVE_DIAGNOSTIC_DROP_TEXT};
    fields[1] = (NativeDiagnosticField){.offset=8, .name_length=0, .type=STR, .drop_kind=NATIVE_DIAGNOSTIC_DROP_TEXT};
    fields[2] = (NativeDiagnosticField){.offset=16, .name_length=4, .type=I32};
    fields[3] = (NativeDiagnosticField){.offset=24, .name_length=8, .type=STR};
    struct OutcomePacket {
        const NativeDiagnosticAlternative *alternative;
        unsigned char *first, *second;
        uint64_t scalar;
        unsigned char *static_header;
    } packet = {.first = a, .second = b, .static_header = immortal};
    _Static_assert(offsetof(struct OutcomePacket, first) == sizeof(NativeDiagnosticPacket), "native packet layout");
    unsigned char *storage = (unsigned char *)(void *)&packet;
    ReasonPayload reason = reason_native_payload(plan, OUTCOME_ERROR_TAG, storage);
    replace_native_reason(&reason, plan, OUTCOME_ERROR_TAG, storage);
    assert(reason.address == storage);
    assert(!replaced && !released_a && !released_b);
    bool take_first = nondet_bool();
    unsigned char *moved = NULL;
    assert(take_native_text_field(reason, take_first ? 0 : 8, &moved));
    assert(moved == (take_first ? a : b));
    unsigned char *again = moved;
    assert(take_native_text_field(reason, take_first ? 0 : 8, &again) && !again);
    assert(!take_native_text_field(reason, 32, &again));
    drop_native_outcome_fields(reason, release_text, release_list);
    assert(released_a == !take_first && released_b == take_first);
    release_text(moved);
    assert(released_a == 1 && released_b == 1);
}
