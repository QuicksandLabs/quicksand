#include "relocation.h"
#include <assert.h>

#ifndef RELOCATION_BYTES
#define RELOCATION_BYTES 8
#endif

#ifndef __FRAMAC__
extern uint64_t nondet_uint64_t(void);
#endif

static void check(size_t size, size_t offset, uint64_t origin, uint64_t target) {
    uint8_t data[RELOCATION_BYTES];
    uint8_t previous[RELOCATION_BYTES];
    for (unsigned i = 0; i < sizeof(data); ++i) {
#ifdef __FRAMAC__
        previous[i] = data[i] = (uint8_t)(0xa5 ^ i);
#else
        previous[i] = data[i] = (uint8_t)nondet_uint64_t();
#endif
    }
    bool accepted = put_relative32(data, size, offset, origin, target);
    uint64_t low = origin < 2147483648 ? 0 : origin - 2147483648;
    uint64_t high = UINT64_MAX - origin < INT32_MAX ? UINT64_MAX : origin + INT32_MAX;
    assert(accepted == (size >= 4 && offset <= size - 4 && low <= target && target <= high));
    for (unsigned i = 0; i < sizeof(data); ++i)
        if (!accepted || i < offset || i - offset >= 4) assert(data[i] == previous[i]);
    if (accepted) {
        uint64_t bits = 0;
        for (unsigned i = 0; i < 4; ++i) bits |= (uint64_t)data[offset + i] << (8 * i);
        if (bits > INT32_MAX) assert(origin - (UINT64_C(4294967296) - bits) == target);
        else assert(origin + bits == target);
    }
}

int main(void) {
#ifdef __FRAMAC__
    const uint64_t endpoints[] = {0, 1, INT32_MAX, 2147483648, UINT64_MAX - INT32_MAX, UINT64_MAX};
    for (unsigned i = 0; i < sizeof(endpoints) / sizeof(*endpoints); ++i)
        for (unsigned j = 0; j < sizeof(endpoints) / sizeof(*endpoints); ++j) {
            check(RELOCATION_BYTES, i, endpoints[i], endpoints[j]);
            check(j, SIZE_MAX, endpoints[i], endpoints[j]);
        }
#else
    size_t size = nondet_uint64_t();
    if (size <= RELOCATION_BYTES)
        check(size, nondet_uint64_t(), nondet_uint64_t(), nondet_uint64_t());
#endif
    return 0;
}
