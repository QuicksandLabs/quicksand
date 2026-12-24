#include "type_relation_bits.h"
#include "type_relation_sparse.h"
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
    // Both high IDs and distinct lower terms participate in the key.
    unsigned a = nondet_uint() & 32767u, b = nondet_uint() & 32767u;
    unsigned x = (nondet_uint() & 32767u) | 512u;
    unsigned y = (nondet_uint() & 32767u) | 512u;
    uint64_t first = type_relation_key(a,x), second = type_relation_key(b,y);
    assert(first && second && ((first == second) == (a == b && x == y)));
    uint64_t small[4] = {0}, grown[8] = {0};
    size_t p = type_relation_sparse_slot(small,4,first);
    assert(p < 4); small[p] = first;
    size_t q = type_relation_sparse_slot(small,4,second);
    assert(q < 4 && (!small[q] || small[q] == second));
    if (first != second) assert(p != q);
    small[q] = second;
    assert(small[type_relation_sparse_slot(small,4,first)] == first);
    assert(small[type_relation_sparse_slot(small,4,second)] == second);
    for (unsigned j = 0; j < 4; ++j) if (small[j]) {
        size_t at = type_relation_sparse_slot(grown,8,small[j]);
        assert(at < 8 && (!grown[at] || grown[at] == small[j]));
        grown[at] = small[j];
    }
    assert(grown[type_relation_sparse_slot(grown,8,first)] == first);
    assert(grown[type_relation_sparse_slot(grown,8,second)] == second);
    return 0;
}
