#include "../../runtime/task_reason.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    struct Message { size_t length; unsigned char text[9]; } message = {0};
    _Static_assert(offsetof(struct Message, text) == TEXT_PREFIX, "whole text header");
    size_t length = nondet_unsigned();
    __ESBMC_assume(length <= 8);
    message.length = length;
    Value reason = bytes(message.text, (int64_t)length);
    const unsigned char *header = NULL;
    assert(capture_reason_header(P_CUSTOM, reason, &header));
    assert(header == (const unsigned char *)&message);
    Value restored = reason_header_value(header);
    assert(restored.bits == reason.bits && restored.length == reason.length &&
           restored.stride == 1 && !restored.owner);
    reason.length++;
    assert(!capture_reason_header(P_CUSTOM, reason, &header) && !header);
    reason.owner = (Allocation *)(void *)&message;
    assert(!capture_reason_header(P_CUSTOM, reason, &header) && !header);
    assert(!capture_reason_header(E_MEMORY, reason, &header) && !header);
    reason.owner = NULL;
    assert(capture_reason_header(E_MEMORY, reason, &header) && !header);
    restored = reason_header_value(NULL);
    assert(!restored.bits && !restored.length && !restored.owner);
    _Alignas(Allocation) unsigned char block[sizeof(Allocation) + TEXT_PREFIX + 9] = {0};
    unsigned char *owned = block + offsetof(Allocation, data);
    __builtin_memcpy(owned, &length, TEXT_PREFIX);
    restored = reason_owned_header_value(owned);
    assert(restored.owner == (Allocation *)(void *)block);
    assert(restored.bits == (uintptr_t)(owned + TEXT_PREFIX));
    assert(restored.length == (int64_t)length && restored.stride == 1);
    restored = reason_owned_header_value(NULL);
    assert(!restored.bits && !restored.length && !restored.owner);

}
