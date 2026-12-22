#ifndef QS_TEXT_OWNERSHIP_H
#define QS_TEXT_OWNERSHIP_H

#include "text_origin.h"
#include <stddef.h>

typedef struct {
    int target, next;
    bool proven;
} TextOwnershipEdge;

static inline void prove_owned_edges(TextOrigin *origins, int slots, unsigned *pending,
                                     const int *heads, TextOwnershipEdge *edges, int *queue) {
    size_t begin = 0, end = 0;
    for (int j = 1; j < slots; ++j)
        if (origins[j].parent == j && origins[j].whole && !origins[j].blocked && !pending[j])
            queue[end++] = j;
    while (begin < end) {
        int source = queue[begin++];
        for (int n = heads[source]; n; n = edges[n].next) {
            edges[n].proven = true;
            int dst = edges[n].target;
            origins[dst].whole = true;
            if (!--pending[dst] && !origins[dst].blocked) queue[end++] = dst;
        }
    }
}

#endif
