#include "text_ownership.h"
#include <assert.h>

#ifndef OWNERSHIP_NODES
#define OWNERSHIP_NODES 3
#endif
#define SLOTS (OWNERSHIP_NODES + 1)
#define EDGES (OWNERSHIP_NODES * OWNERSHIP_NODES)

extern bool nondet_bool(void);
extern unsigned nondet_uint(void);

static int edge_id(int source, int target) {
    return (source - 1) * OWNERSHIP_NODES + target;
}

/* Model the local copy/drop elimination on a reference count vector:
 * acquire the copied source, clear the previous destination, clear the
 * dead copy. A direct clear of the previous destination has the same
 * final counts, including same-owner aliases and static/empty text.
 * This checks the accounting identity, not the compiler's IR traversal. */
static void dead_copy_accounting(void) {
    unsigned source = nondet_uint(), old = nondet_uint();
    if (source > 2 || old > 2) return;
    unsigned before[3] = {0, nondet_uint(), nondet_uint()};
    for (unsigned j = 1; j <= 2; ++j)
        if (before[j] > 1024 || before[j] < (unsigned)(source == j) + (unsigned)(old == j))
            return;
    unsigned retained[3] = {0, before[1], before[2]};
    unsigned direct[3] = {0, before[1], before[2]};
    if (source) ++retained[source];
    if (old) { --retained[old]; --direct[old]; }
    if (source) --retained[source];
    assert(retained[1] == direct[1]);
    assert(retained[2] == direct[2]);
}

int main(void) {
    dead_copy_accounting();
    TextOrigin origins[SLOTS] = {0};
    unsigned pending[SLOTS] = {0};
    int heads[SLOTS] = {0}, queue[SLOTS] = {0};
    TextOwnershipEdge edges[EDGES + 1] = {0};
    bool seed[SLOTS] = {0}, blocked[SLOTS] = {0}, ready[SLOTS] = {0};
    bool dependency[SLOTS][SLOTS] = {{0}};
    for (int j = 1; j < SLOTS; ++j) {
        origins[j].parent = j;
        seed[j] = origins[j].whole = nondet_bool();
        blocked[j] = origins[j].blocked = nondet_bool();
    }
    for (int source = 1; source < SLOTS; ++source)
        for (int target = 1; target < SLOTS; ++target) {
            if (!(dependency[source][target] = nondet_bool())) continue;
            int edge = edge_id(source, target);
            edges[edge] = (TextOwnershipEdge){target, heads[source], false};
            heads[source] = edge;
            ++pending[target];
        }
    for (int round = 0; round < OWNERSHIP_NODES; ++round) {
        for (int node = 1; node < SLOTS; ++node) {
            bool any = seed[node], all = true;
            for (int source = 1; source < SLOTS; ++source) {
                if (dependency[source][node]) {
                    any = true;
                    all &= ready[source];
                }
            }
            if (!blocked[node] && any && all) ready[node] = true;
        }
    }
    prove_owned_edges(origins, SLOTS, pending, heads, edges, queue);
    for (int source = 1; source < SLOTS; ++source)
        for (int target = 1; target < SLOTS; ++target)
            assert(edges[edge_id(source, target)].proven == (dependency[source][target] && ready[source]));
    for (int target = 1; target < SLOTS; ++target) {
        unsigned remaining = 0;
        for (int source = 1; source < SLOTS; ++source)
            if (dependency[source][target] && !ready[source]) ++remaining;
        assert(pending[target] == remaining);
        assert(ready[target] == (origins[target].whole && !origins[target].blocked && !pending[target]));
    }
    return 0;
}
