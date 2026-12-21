#include "sample_layout.h"
#include <assert.h>
#include <stdio.h>

static void check_keys(void) {
    static const uint64_t real[] = {
        UINT64_C(0xfff0000000000000), UINT64_C(0xbff0000000000000),
        UINT64_C(0x8000000000000001), UINT64_C(0x8000000000000000),
        0, 1, UINT64_C(0x3ff0000000000000), UINT64_C(0x7ff0000000000000)
    };
    static const uint64_t signed_order[] = {
        UINT64_C(0x8000000000000000), UINT64_MAX - 1, UINT64_MAX,
        0, 1, UINT64_C(0x7fffffffffffffff)
    };
    for (size_t i = 0; i < sizeof(real) / sizeof(*real); ++i) {
        if (i) assert(sample_key(REAL_SAMPLE, real[i - 1]) < sample_key(REAL_SAMPLE, real[i]));
    }
    for (size_t i = 1; i < sizeof(signed_order) / sizeof(*signed_order); ++i)
        assert(sample_key(SIGNED_SAMPLE, signed_order[i - 1]) < sample_key(SIGNED_SAMPLE, signed_order[i]));
    uint64_t bits = 1;
    for (unsigned i = 0; i < 1024; ++i) {
        for (SampleOrder order = UNORDERED_SAMPLE; order <= REAL_SAMPLE; ++order)
            assert(sample_bits(order, sample_key(order, bits)) == bits);
        bits = bits * UINT64_C(6364136223846793005) + 1;
    }
}

static void check_layout(void) {
    static const struct { unsigned sites, capacity; } cases[] = {
        {1, 1024}, {32, 1024}, {33, 2048}, {64, 2048}, {65, 4096},
        {128, 4096}, {129, 8192}, {256, 8192}, {257, 16384},
        {512, 16384}, {513, 32768}, {1024, 32768}, {SAMPLE_SITES, 32768}
    };
    assert(!sample_space(0, SAMPLE_RECORDS));
    assert(!sample_layout(UINT32_MAX, 0));
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        unsigned sites = cases[i].sites, capacity = cases[i].capacity;
        assert(sample_capacity(sites) == capacity);
        uint64_t layout = sample_layout(UINT32_MAX, sites);
        assert((uint32_t)layout == UINT32_MAX);
        assert(((layout >> 32) & UINT16_MAX) == sites);
        assert((layout >> 48) == capacity - 1);
        assert(sample_space(sites, 1) - sample_space(sites, 0) == 3);
        assert(sample_space(sites, 0) == 1 + SAMPLE_ROLES + (sites + capacity) * 16);
    }
    assert(sample_id(0, SAMPLE_GLOBAL) == 1);
    for (unsigned role = 0; role + 1 < SAMPLE_ROLES; ++role)
        assert(sample_id(SAMPLE_SITES - 1, role) < sample_id(0, role + 1));
}

int main(void) {
    check_keys();
    check_layout();
    puts("Sample ordering, key round trips and layout boundaries passed");
    return 0;
}
