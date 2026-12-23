#include "principal_spread.h"
#include <stdint.h>
#include <assert.h>

extern unsigned nondet_uint(void);

int main(void) {
    unsigned n = nondet_uint();
    unsigned before = nondet_uint(), after = nondet_uint();
    unsigned count = 0x5a;
    bool ok = principal_spread_arity(n, before, after, &count);
    uint64_t fixed = (uint64_t)before + after;
    assert(ok == (fixed <= n));
    if (ok) {
        assert(fixed + count == n);
        if (count) {
            unsigned i = nondet_uint();
            __ESBMC_assume(i < count);
            assert(before + i >= before && before + i < n - after);
        }
    } else assert(count == 0x5a);
    unsigned limit = nondet_uint(), slots = nondet_uint(), position = nondet_uint();
    bool spread = nondet_uint() != 0;
    __ESBMC_assume(slots <= limit);
    RestSlotAction action = rest_slot_action(position, slots, limit, spread);
    assert((action == REST_REPLACE) == (position < slots && spread));
    assert((action == REST_DUPLICATE) == (position < slots && !spread));
    assert((action == REST_APPEND) == (position == slots && slots < limit));
    if (action == REST_REPLACE) assert(position < limit);
    if (action == REST_APPEND) assert(position < limit && slots + 1 <= limit);
    bool names = nondet_uint() != 0, keywords = nondet_uint() != 0;
    unsigned tuple_count = nondet_uint();
    assert(rest_tuple_accepts(0, names, keywords));
    if (tuple_count) assert(rest_tuple_accepts(tuple_count, names, keywords) == (names == keywords));
    return 0;
}
