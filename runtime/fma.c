#include "runtime.h"
#include "native_fma.h"

uint64_t rt_fma_native(State *s, uint64_t x, uint64_t y, uint64_t z, unsigned info) {
    (void)s;
    return fused_bits(info & 255, x, y, z);
}
