#include "value_owner_pair.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

enum { SLOTS = 4, FRESH = SLOTS, DEAD = SLOTS + 1 };

int main(void) {
    unsigned before[SLOTS], after[SLOTS];
    for (unsigned j = 0; j < SLOTS; ++j)
        before[j] = after[j] = nondet_unsigned() % SLOTS;
    int a = (int)(nondet_unsigned() % SLOTS), b = (int)(nondet_unsigned() % SLOTS);
    int left = a, right = b;
    int dst = (int)(nondet_unsigned() % SLOTS), source = (int)(nondet_unsigned() % SLOTS);
    unsigned operation = nondet_unsigned() % 3;
    bool copy = operation == 0;
    after[dst] = copy ? before[source] : operation == 1 ? FRESH : DEAD;
    OwnerPairStep result = value_owner_pair_step(&left, &right, a == dst, b == dst,
        copy && a == dst, copy && b == dst, source);
    bool related = after[a] == after[b];
    if (a == b) {
        assert(result == OWNER_PAIR_SAME && related);
    } else if (!copy && (a == dst || b == dst)) {
        assert(result == OWNER_PAIR_KILLED && !related);
    } else {
        assert(result != OWNER_PAIR_KILLED);
        assert(left == (copy && a == dst ? source : a));
        assert(right == (copy && b == dst ? source : b));
        assert(related == (before[left] == before[right]));
        assert((result == OWNER_PAIR_SAME) == (left == right));
        if (result == OWNER_PAIR_SAME) assert(related);
    }
}
