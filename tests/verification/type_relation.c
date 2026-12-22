#include "type_relation_bits.h"
#include <assert.h>

extern unsigned nondet_uint(void);
extern uint64_t nondet_uint64_t(void);

int main(void) {
    unsigned upper = nondet_uint(), other = nondet_uint();
    if (upper >= TYPE_RELATION_TERMS || other >= TYPE_RELATION_TERMS) return 0;
    uint64_t seen[TYPE_RELATION_WORDS], before[TYPE_RELATION_WORDS];
    for (unsigned j = 0; j < TYPE_RELATION_WORDS; ++j) before[j] = seen[j] = nondet_uint64_t();
    const bool previous = type_relation_seen(seen, other);
    type_relation_mark(seen, upper);
    assert(type_relation_seen(seen, upper));
    if (upper != other) assert(type_relation_seen(seen, other) == previous);
    uint64_t bit = UINT64_C(1) << (upper % 64);
    for (unsigned j = 0; j < TYPE_RELATION_WORDS; ++j)
        assert(seen[j] == (before[j] | (j == upper / 64 ? bit : 0)));
    // Admission of the same edge again is idempotent.
    type_relation_mark(seen, upper);
    for (unsigned j = 0; j < TYPE_RELATION_WORDS; ++j)
        assert(seen[j] == (before[j] | (j == upper / 64 ? bit : 0)));
    return 0;
}
