#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

extern uint64_t nondet_uint64_t(void);
extern uint32_t nondet_uint32_t(void);

int main(void) {
    uint64_t a = nondet_uint64_t(), b = nondet_uint64_t();
    uint32_t left = nondet_uint32_t(), right = nondet_uint32_t();
    __ESBMC_assume(left && right);
    // Model the ordered subtraction emitted for disjoint native addresses.
    // It remains defined even at the very top of the address space.
    bool disjoint = a <= b ? b - a >= left : a - b >= right;
    if (a <= UINT64_MAX - left && b <= UINT64_MAX - right)
        assert(disjoint == (a + left <= b || b + right <= a));
    if (a == b) assert(!disjoint);
    uint32_t column = nondet_uint32_t(), outer = nondet_uint32_t();
    uint32_t inner = nondet_uint32_t(), child = nondet_uint32_t();
    __ESBMC_assume(outer <= column && inner <= column - outer &&
                   child <= column - outer - inner);
    assert(outer + inner + child <= column);
    return 0;
}
