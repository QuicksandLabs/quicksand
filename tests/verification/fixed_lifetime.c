#include "fixed_lifetime.h"
#include <assert.h>

#ifndef LIFETIME_TARGETS
#define LIFETIME_TARGETS 4
#endif
#define BASE (LIFETIME_TARGETS * 2)

extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);

int main(void) {
    FixedEntries tree[BASE * 2] = {0};
    bool edge[LIFETIME_TARGETS + 1][LIFETIME_TARGETS + 1] = {{0}};
    for (int target = 1; target <= LIFETIME_TARGETS; ++target) {
        for (int source = 1; source <= LIFETIME_TARGETS; ++source)
            if ((edge[source][target] = nondet_bool()))
                tree[BASE + target] = fixed_entries_join(tree[BASE + target], (FixedEntries){source, source});
    }
    for (size_t j = BASE - 1; j; --j)
        tree[j] = fixed_entries_join(tree[2 * j], tree[2 * j + 1]);
    int definition = (int)(nondet_unsigned() % LIFETIME_TARGETS) + 1;
    int last = (int)(nondet_unsigned() % LIFETIME_TARGETS) + 1;
    if (definition >= last) return 0;
    FixedEntries entries = fixed_entries_between(tree, BASE, definition + 1, last);
    FixedEntries linear = {0};
    bool entry_bypass = false;
    for (int target = definition + 1; target <= last; ++target) {
        FixedEntries item = tree[BASE + target];
        linear = fixed_entries_join(linear, item);
        for (int source = 1; source <= LIFETIME_TARGETS; ++source)
            if (edge[source][target] && (source <= definition || source > last)) entry_bypass = true;
    }
    assert(entries.first == linear.first && entries.last == linear.last);
    FixedLifetime life = {0};
    fixed_lifetime_define(&life, definition);
    fixed_lifetime_use(&life, last);
    assert(fixed_lifetime_admits(life, entries) == !entry_bypass);
    fixed_lifetime_define(&life, definition);
    assert(!fixed_lifetime_admits(life, entries));
    life = (FixedLifetime){0};
    fixed_lifetime_use(&life, definition);
    fixed_lifetime_define(&life, last);
    assert(!fixed_lifetime_admits(life, (FixedEntries){0}));
    return 0;
}
