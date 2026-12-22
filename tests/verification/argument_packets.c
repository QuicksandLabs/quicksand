#include "types.h"
#include "argument_layout.h"
#include <assert.h>

#ifndef PACKET_SLOTS
#define PACKET_SLOTS 8
#endif

extern uint64_t nondet_uint64_t(void);

int main(void) {
    uint64_t mask = nondet_uint64_t() & ((UINT64_C(1) << PACKET_SLOTS) - 1);
    size_t words = 0;
    for (size_t j = 0; j <= PACKET_SLOTS; ++j) {
        assert(typed_argument_packet_word(mask, j) == words);
        assert(typed_argument_packet_offset(mask, j) == 8 * words);
        if (j < PACKET_SLOTS) words += 1 + ((mask >> j) & 1);
    }
    size_t bytes = typed_argument_packet_bytes(mask, PACKET_SLOTS);
    assert(bytes >= words * 8 && bytes <= words * 8 + 8 && bytes % 16 == 0);
    uint64_t high = UINT64_C(1) << 63;
    assert(typed_argument_packet_word(high, 63) == 63);
    assert(typed_argument_packet_word(high, 64) == 65);
    assert(typed_argument_packet_offset(high, 64) == 520);
    int first = (int)(nondet_uint64_t() & 65535);
    int count = (int)(nondet_uint64_t() & 65535);
    int owner = (int)(nondet_uint64_t() & 65535);
    assert(packet_writes_slot(first, count, owner) ==
           (first != 0 && owner >= first && owner < first + count));
    return 0;
}
