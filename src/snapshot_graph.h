#ifndef QS_SNAPSHOT_GRAPH_H
#define QS_SNAPSHOT_GRAPH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

/* A derived borrowed window inherits the physical owner of its
 * parent. An independent parent is itself the physical owner. */
static inline int snapshot_owner_anchor(int source, int parent_anchor, bool parent_borrowed) {
    return parent_borrowed ? parent_anchor : source;
}

typedef struct {
    int next, branch;             // -1 denotes termination
    int move_from, move_to;       // a proven sole-owner transfer
    int destroy;                  // destruction/replacement of one logical slot
    bool read, invalidates;       // a read of this group and a possible source change
    bool shares;                  // proven read-only alias forks the generation
} SnapshotNode;

/* Explore each reachable instruction / owning binding / invalidation
 * state. State is entirely compiler data. If a source change can reach
 * a subsequent use of the current snapshot, it needs independent bytes.
 * A transfer changes the owning binding; a read-only alias forks the
 * tracked binding. Dropping or replacing that binding ends its use. The caller supplies exactly 2*n*m
 * state entries, and each is enqueued at most once. Invalid graph
 * metadata conservatively requires a copy. */
static inline bool snapshot_graph_requires_copy(const SnapshotNode *graph, size_t n, size_t m,
                                                 int start, int owner, unsigned char *seen, size_t *queue) {
    if (start < 0) return false;
    if (!n || !m || m > INT_MAX || n > SIZE_MAX / m / 2 || (size_t)start >= n || owner < 0 || (size_t)owner >= m) return true;
    size_t states = 2 * n * m;
    for (size_t j = 0; j < states; ++j) seen[j] = 0;
    size_t first = ((size_t)owner * n + (size_t)start) * 2;
    seen[first] = 1;
    queue[0] = first;
    size_t head = 0, end = 1;
    while (head < end) {
        size_t state = queue[head++];
        size_t binding = (state / 2) / n, pc = (state / 2) % n;
        bool bad = (state & 1) != 0;
        SnapshotNode node = graph[pc];
        if (node.destroy == (int)binding && node.move_from != (int)binding) continue;
        if (node.move_to == (int)binding && node.move_from != (int)binding) continue;
        bad |= node.invalidates;
        if (bad && node.read) return true;
        size_t fork = m;
        if (node.move_from == (int)binding) {
            if (node.move_to < 0 || (size_t)node.move_to >= m) return true;
            if (node.shares) fork = (size_t)node.move_to;
            else binding = (size_t)node.move_to;
        }
        int edges[] = {node.next, node.branch};
        size_t bindings[] = {binding, fork};
        for (unsigned k = 0; k < 2; ++k) {
            if (bindings[k] >= m) continue;
            for (unsigned j = 0; j < 2; ++j) {
                if (edges[j] < 0) continue;
                if ((size_t)edges[j] >= n) return true;
                size_t next = (bindings[k] * n + (size_t)edges[j]) * 2 + bad;
                if (!seen[next]) {
                    if (end >= states) return true;
                    seen[next] = 1;
                    queue[end++] = next;
                }
            }
        }
    }
    return false;
}

#endif
