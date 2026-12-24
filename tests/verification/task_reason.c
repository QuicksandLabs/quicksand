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
    assert(!payload.view_owner && !payload.count_or_owned && !payload.span && !reason_payload_owns(&payload));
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
    assert(!payload.view_owner && payload.count_or_owned == 1 && !payload.span && reason_payload_owns(&payload));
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
}
