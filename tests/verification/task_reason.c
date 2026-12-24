#include "../../runtime/task_reason.h"
#include "runtime_specialization.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);
extern int64_t nondet_int64_t(void);

int main(void) {
    bool outside = nondet_bool(), generic = nondet_bool(), static_header = nondet_bool(), owned_header = nondet_bool();
    assert(runtime_reason_codes_only(outside, generic, static_header, owned_header) ==
           !(outside || generic || static_header || owned_header));
    assert(runtime_reason_headers_only(outside, generic) == !(outside || generic));
    assert(runtime_reason_static_headers_only(outside,generic,owned_header) ==
           !(outside || generic || owned_header));
    struct Message { size_t length; unsigned char text[9]; } message = {0};
    _Static_assert(offsetof(struct Message, text) == TEXT_PREFIX, "whole text header");
    size_t length = nondet_unsigned();
    __ESBMC_assume(length <= 8);
    message.length = length;
    Value reason = bytes(message.text, (int64_t)length);
    ReasonPayload payload;
    assert(reason_payload_from_value(reason, &payload));
    const unsigned char *header = NULL;
    assert(capture_reason_header(P_CUSTOM, payload, &header));
    assert(header == (const unsigned char *)&message);
    payload = reason_header_payload((const unsigned char *)&message, false);
    assert(!payload.view_owner && !payload.count_or_owned && payload.form == REASON_HEADER && !reason_payload_owns(&payload));
    Value restored = reason_payload_value(&payload);
    assert(restored.bits == reason.bits && restored.length == reason.length &&
           restored.stride == 1 && !restored.owner);
    assert(capture_reason_header(P_CUSTOM, payload, &header) && header == (const unsigned char *)&message);
    reason.length++;
    assert(reason_payload_from_value(reason, &payload));
    assert(!capture_reason_header(P_CUSTOM, payload, &header) && !header);
    reason.owner = (Allocation *)(void *)&message;
    assert(reason_payload_from_value(reason, &payload));
    assert(!capture_reason_header(P_CUSTOM, payload, &header) && !header);
    assert(!capture_reason_header(E_MEMORY, payload, &header) && !header);
    reason.owner = NULL;
    assert(reason_payload_from_value(reason, &payload));
    assert(capture_reason_header(E_MEMORY, payload, &header) && !header);
    payload = reason_header_payload(NULL, false);
    restored = reason_payload_value(&payload);
    assert(!restored.bits && !restored.length && !restored.owner);
    _Alignas(Allocation) unsigned char block[sizeof(Allocation) + TEXT_PREFIX + 9] = {0};
    unsigned char *owned = block + offsetof(Allocation, data);
    __builtin_memcpy(owned, &length, TEXT_PREFIX);
    unsigned char *slot = owned;
    payload = move_reason_header(&slot);
    assert(!slot && payload.address == owned);
    assert(!payload.view_owner && payload.count_or_owned == 1 && payload.form == REASON_HEADER && reason_payload_owns(&payload));
    restored = reason_payload_value(&payload);
    assert(restored.owner == (Allocation *)(void *)block);
    assert(restored.bits == (uintptr_t)(owned + TEXT_PREFIX));
    assert(restored.length == (int64_t)length && restored.stride == 1);
    assert(!capture_reason_header(P_CUSTOM, payload, &header) && !header);
    payload = reason_header_payload(NULL, true);
    restored = reason_payload_value(&payload);
    assert(!restored.bits && !restored.length && !restored.owner);
    // Only contiguous byte spans survive the legacy adapter, including
    // the largest representable count; reject non-unit strides.
    reason.length = nondet_int64_t();
    reason.stride = nondet_int64_t();
    bool valid = reason.length >= 0 && reason.length <= MAX_LENGTH &&
                 (reason.stride == 1 || (!reason.stride && !reason.length));
    assert(reason_payload_from_value(reason, &payload) == valid);
    if (valid) {
        restored = reason_payload_value(&payload);
        assert(restored.bits == reason.bits && restored.owner == reason.owner);
        assert(reason_payload_owns(&payload) == (reason.owner != NULL));
        assert(restored.length == reason.length && restored.stride == 1);
    }
    _Alignas(NativeDiagnosticPlan) unsigned char plan_bytes[sizeof(NativeDiagnosticPlan) +
        2 * sizeof(NativeDiagnosticAlternative)] = {0};
    NativeDiagnosticPlan *plan = (NativeDiagnosticPlan *)(void *)plan_bytes;
    plan->count = 2;
    plan->payload_bytes = 8;
    plan->alternatives[0] = (NativeDiagnosticAlternative){.tag = OUTCOME_ERROR_TAG, .payload_type = 256, .payload_bytes = 8, .plan_offset = sizeof(*plan)};
    plan->alternatives[1] = (NativeDiagnosticAlternative){.tag = OUTCOME_ERROR_TAG + 1, .payload_type = 257, .payload_bytes = 8, .plan_offset = sizeof(*plan) + sizeof(NativeDiagnosticAlternative)};
    uint64_t bits = (uint64_t)nondet_int64_t();
    _Alignas(NativeDiagnosticPacket) unsigned char packet_bytes[sizeof(NativeDiagnosticPacket) + 8];
    NativeDiagnosticPacket *packet = (NativeDiagnosticPacket *)(void *)packet_bytes;
    __builtin_memcpy(packet->data, &bits, sizeof(bits));
    unsigned tag = nondet_unsigned();
    __ESBMC_assume(tag >= OUTCOME_ERROR_TAG && tag <= OUTCOME_ERROR_TAG + 1);
    payload = reason_native_payload(plan, tag, packet_bytes);
    assert(payload.form == REASON_NATIVE && payload.address == packet_bytes && !payload.view_owner && !payload.count_or_owned);
    assert(!reason_payload_owner(&payload) && !reason_payload_owns(&payload));
    assert(!capture_native_reason_header(E_CUSTOM, payload, &header) && !header);
    const NativeDiagnosticAlternative *native = native_reason_packet(payload)->alternative;
    assert(native && native->payload_type == 256u + tag - OUTCOME_ERROR_TAG && native->payload_bytes == 8);
    assert(native_diagnostic_plan(native) == plan);
    _Alignas(NativeDiagnosticPacket) unsigned char dest[4 * (sizeof(NativeDiagnosticPacket) + 8)];
    size_t stride = sizeof(NativeDiagnosticPacket) + 8;
    NativeDiagnosticTarget target = native_diagnostic_target(dest, stride, (ReasonPayload){0}, (ReasonPayload){0});
    assert(target.primary == dest && target.secondary == dest + stride);
    assert(copy_native_reason(&payload, target.primary, target.primary_bytes));
    assert(payload.address == dest && native_reason_packet(payload)->alternative == native);
    uint64_t copied;
    __builtin_memcpy(&copied, native_reason_packet(payload)->data, sizeof(copied));
    assert(copied == bits && !reason_payload_owns(&payload));
    ReasonPayload other = payload;
    assert(copy_native_reason(&other, target.secondary, target.secondary_bytes));
    target = native_diagnostic_target(dest, stride, payload, other);
    assert(target.primary == dest + 2 * stride && target.secondary == dest + 3 * stride);
    assert(!copy_native_reason(&payload, target.primary, stride - 1) && payload.address == dest);
    assert(!native_outcome_alternative(plan, 0));
    plan->alternatives[1].payload_bytes = 9;
    assert(!native_outcome_alternative(plan, OUTCOME_ERROR_TAG + 1));

}
