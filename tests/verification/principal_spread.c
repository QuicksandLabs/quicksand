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
    return 0;
}
