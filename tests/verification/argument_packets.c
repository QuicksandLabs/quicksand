#include "types.h"
#include "argument_layout.h"
#include <assert.h>

#ifndef PACKET_SLOTS
#define PACKET_SLOTS 8
#endif

extern uint64_t nondet_uint64_t(void);

int main(void) {
    uint64_t mask = nondet_uint64_t() & ((UINT64_C(1) << PACKET_SLOTS) - 1);
    uint64_t fixed = nondet_uint64_t() & mask;
    uint64_t text = nondet_uint64_t() & ~mask & ((UINT64_C(1) << PACKET_SLOTS) - 1);
    uint64_t pairs = typed_argument_pair_mask(mask, fixed, text);
    assert((pairs & fixed) == 0);
    assert((pairs & text) == text);
    assert((pairs & mask) == (mask & ~fixed));
    assert(typed_argument_packet_word(pairs, PACKET_SLOTS) + (size_t)__builtin_popcountll(fixed) ==
           typed_argument_packet_word(mask | text, PACKET_SLOTS));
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
    unsigned start = (unsigned)(nondet_uint64_t() & 127);
    unsigned amount = (unsigned)(nondet_uint64_t() & 127);
    bool intersects = false;
    for (unsigned j = 1; j <= PACKET_SLOTS; ++j)
        if (start && j >= start && j - start < amount && (mask & (UINT64_C(1) << (j - 1)))) intersects = true;
    assert(packet_mask_has_range(mask, start, amount) == intersects);
    assert(packet_mask_has_range(high, 64, 1));
    assert(!packet_mask_has_range(high, 1, 63));
    int first = (int)(nondet_uint64_t() & 65535);
    int count = (int)(nondet_uint64_t() & 65535);
    int owner = (int)(nondet_uint64_t() & 65535);
    assert(packet_writes_slot(first, count, owner) ==
           (first != 0 && owner >= first && owner < first + count));
    int32_t a = (int32_t)nondet_uint64_t(), b = (int32_t)nondet_uint64_t();
    assert(packet_stride_join(a, b) == packet_stride_join(b, a));
    assert(packet_stride_join(a, a) == a);
    assert(packet_stride_join(a, 0) == a);
    assert(packet_stride_join(a, INT32_MIN) == INT32_MIN);
    if (a && b && a != b) assert(packet_stride_join(a, b) == INT32_MIN);
    uint32_t length = (uint32_t)nondet_uint64_t();
    uint64_t word = packet_span_word(length, a);
    assert((uint32_t)word == length);
    assert((uint32_t)(word >> 32) == (uint32_t)a);
    assert((int32_t)(uint32_t)(word >> 32) == a);
    return 0;
}
