#include "table_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

static unsigned count_bits(unsigned bits) {
    unsigned n = 0;
    for (unsigned i = 0; i < 8; ++i) n += (bits >> i) & 1;
    return n;
}

int main(void) {
    unsigned before = nondet_unsigned(), source = nondet_unsigned();
    __ESBMC_assume(before < 256 && source < 256);
    unsigned total = count_bits(before | source);
    uint32_t capacity = table_capacity(total);
    assert(capacity >= TABLE_MINIMUM);
    assert(total <= table_limit(capacity));
    unsigned length = count_bits(before), present = before;
    for (unsigned k = 0; k < 8; ++k) {
        if (!(source & (1u << k)) || (present & (1u << k))) continue;
        assert(length < table_limit(capacity));
        present |= 1u << k;
        ++length;
    }
    assert(present == (before | source) && length == total);
}
