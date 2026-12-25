#include "lazy_array_layout.h"
#include <assert.h>

extern uint64_t nondet_uint64_t(void);

int main(void) {
    uintptr_t address = nondet_uint64_t();
    size_t bytes = nondet_uint64_t();
    if (bytes > MAX_STACK || bytes > UINTPTR_MAX - address) return 0;
    LazyArrayLayout layout;
    if (!lazy_array_layout(address, bytes, &layout)) {
        assert(bytes < 2 * STACK_GRANULE);
        return 0;
    }
    assert(bytes >= 2 * STACK_GRANULE);
    assert(layout.prefix < STACK_GRANULE && layout.tail < STACK_GRANULE);
    assert(layout.full >= STACK_GRANULE && layout.full % STACK_GRANULE == 0);
    assert(layout.prefix + layout.full <= bytes);
    assert(layout.prefix + layout.full + layout.tail == bytes);
    assert((address + layout.prefix) % STACK_GRANULE == 0);
    assert(address <= address + layout.prefix);
    assert(address + layout.prefix + layout.full <= address + bytes);
    assert(address + layout.prefix + layout.full + layout.tail == address + bytes);
    return 0;
}
