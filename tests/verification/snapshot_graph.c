#include "snapshot_graph.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
/* A branching/backedge graph with a move, a replacement and a terminal.
 * Every read/invalidation combination is symbolic. This is a bounded
 * check of the production worklist against independent relation closure,
 * not a proof of the compiler's entire CFG construction. */
enum { NODES = 3, OWNERS = 2, STATES = 2 * NODES * OWNERS, BAD = STATES };

int main(void) {
    SnapshotNode nodes[NODES] = {
        {.next=1, .branch=2, .move_from=-1, .move_to=-1, .destroy=-1},
        {.next=0, .branch=2, .move_from=0, .move_to=1, .destroy=-1},
        {.next=-1, .branch=-1, .move_from=-1, .move_to=-1, .destroy=0}
    };
    unsigned bits = nondet_unsigned();
    for (unsigned j = 0; j < NODES; ++j) {
        nodes[j].read = (bits >> j) & 1;
        nodes[j].invalidates = (bits >> (j+NODES)) & 1;
    }
    nodes[1].shares = (bits >> (2 * NODES)) & 1;
    unsigned char seen[STATES];
    size_t queue[STATES];
    bool copy = snapshot_graph_requires_copy(nodes, NODES, OWNERS, 0, 0, seen, queue);
    uint16_t reach[STATES + 1] = {0};
    for (unsigned state = 0; state < STATES; ++state) {
        unsigned owner = (state / 2) / NODES, pc = (state / 2) % NODES;
        SnapshotNode node = nodes[pc];
        bool move = node.move_from == (int)owner;
        if (!move && (node.move_to == (int)owner || node.destroy == (int)owner)) continue;
        unsigned bad = (state & 1) | node.invalidates;
        if (bad && node.read) { reach[state] = (uint16_t)(1u << BAD); continue; }
        unsigned out = move ? (unsigned)node.move_to : owner;
        if (node.next >= 0) reach[state] |= (uint16_t)(1u << ((out * NODES + (unsigned)node.next) * 2 + bad));
        if (node.branch >= 0) reach[state] |= (uint16_t)(1u << ((out * NODES + (unsigned)node.branch) * 2 + bad));
        if (move && node.shares) {
            if (node.next >= 0) reach[state] |= (uint16_t)(1u << ((owner * NODES + (unsigned)node.next) * 2 + bad));
            if (node.branch >= 0) reach[state] |= (uint16_t)(1u << ((owner * NODES + (unsigned)node.branch) * 2 + bad));
        }
    }
    for (unsigned k = 0; k <= STATES; ++k)
        for (unsigned j = 0; j <= STATES; ++j)
            if (reach[j] & (1u << k)) reach[j] |= reach[k];
    assert(copy == ((reach[0] & (1u << BAD)) != 0));

    /* Compose two already classified parent windows with another
       formation. A mutation or destruction of the physical anchor
       invalidates the child; dropping only its intermediate borrowed
       binding does not. Exercise all borrow/copy combinations and the
       same production graph walk. */
    bool parent_borrowed = (bits >> 7) & 1;
    bool child_borrowed = (bits >> 8) & 1;
    int first_anchor = snapshot_owner_anchor(0, 0, false);
    int parent_anchor = snapshot_owner_anchor(1, first_anchor, parent_borrowed);
    int child_anchor = snapshot_owner_anchor(2, parent_anchor, child_borrowed);
    assert(child_anchor == (!child_borrowed ? 2 : !parent_borrowed ? 1 : 0));
    int changed = (int)((bits >> 9) & 3);
    SnapshotNode descendant[2] = {
        {.next=1, .branch=-1, .move_from=-1, .move_to=-1, .destroy=-1,
         .invalidates=changed==child_anchor},
        {.next=-1, .branch=-1, .move_from=-1, .move_to=-1, .destroy=-1, .read=true}
    };
    unsigned char child_seen[4];
    size_t child_queue[4];
    assert(snapshot_graph_requires_copy(descendant,2,1,0,0,child_seen,child_queue) == (changed==child_anchor));
    return 0;
}
