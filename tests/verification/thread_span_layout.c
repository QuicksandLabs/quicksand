#include "thread_span_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern uint64_t nondet_uint64_t(void);

int main(void) {
    unsigned count = nondet_unsigned();
    unsigned index = nondet_unsigned();
    unsigned width = 1u << (nondet_unsigned() & 3);
    if (count < 2 || count > TASK_MAX_WORD_CELLS + 1 || index >= count - 1) return 0;
    unsigned bits = thread_span_launch_layout(count, index, width);
    assert((bits & ~UINT16_MAX) == 0);
    ThreadSpanLayout decoded;
    assert(thread_span_launch_decode(bits, &decoded));
    assert(decoded.count == count && decoded.index == index && decoded.width == width);
    unsigned results = nondet_unsigned() & 63;
    size_t packet = task_payload_bytes(count, results, true) + (nondet_unsigned() & 1) * WHOLE_SLOT_SIZE;
    uint64_t length = nondet_uint64_t();
    size_t extra;
    if (thread_span_payload_size(packet, length, width, &extra)) {
        assert(length <= MAX_LENGTH);
        assert(extra == length * width);
        assert(extra <= MAX_HEAP - packet);
        assert(packet + extra <= MAX_HEAP);
        assert((index + 2) * WHOLE_SLOT_SIZE <= packet);
        assert(packet % WHOLE_SLOT_SIZE == 0);
    } else assert(length > MAX_LENGTH || length > (MAX_HEAP - packet) / width);
    return 0;
}
