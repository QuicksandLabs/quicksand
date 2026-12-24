#include "scalar_cell.h"
#include "heap_layout.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
extern uint64_t nondet_uint64_t(void);

int main(void) {
    uint32_t length = nondet_uint32_t(), initial = nondet_uint32_t(), at = initial;
    uint64_t index = nondet_uint64_t();
    bool relative = nondet_uint32_t() % 2, insertion = nondet_uint32_t() % 2;
    if (length > MAX_LENGTH) return 0;
    bool accepted = scalar_mutation_index(length, index, relative, insertion, &at);
    __uint128_t raw = (__uint128_t)index + (relative ? length : 0);
    int64_t old = signed_bits((uint64_t)raw);
    bool valid = old >= 0 && (uint64_t)old <= length && (insertion || (uint64_t)old < length);
    assert(accepted == valid);
    if (!insertion) {
        // The native address formation uses unsigned CMP/JAE after the
        // compile-time-selected relative addition. A negative value is
        // above the length in this ordering, so no second check is needed.
        assert(accepted == ((uint64_t)raw < length));
    }
    if (accepted) {
        assert(at == (uint32_t)old);
        const uint64_t width = 1u << (nondet_uint32_t() % 4);
        uint64_t first = (uint64_t)at * width;
        if (insertion) {
            uint64_t tail = (uint64_t)(length - at) * width;
            assert(first + tail == (uint64_t)length * width);
            assert(first + width + tail == ((uint64_t)length + 1) * width);
        } else {
            uint64_t tail = (uint64_t)(length - at - 1) * width;
            assert(first + width + tail == (uint64_t)length * width);
            assert(first + tail == (uint64_t)(length - 1) * width);
        }
    } else assert(at == initial);
    size_t pop = initial;
    bool popped = scalar_pop_index(length, &pop);
    assert(popped == (length != 0));
    if (popped) {
        size_t width = (size_t)1 << (nondet_uint32_t() % 4);
        assert(pop == (size_t)length - 1 && pop < length);
        assert(pop * width + width == (size_t)length * width);
        assert(pop * width < (size_t)length * width);
    } else assert(pop == initial);
    return 0;
}
