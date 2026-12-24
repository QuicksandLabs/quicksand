#ifndef QS_LAYOUT_COMPONENTS_H
#define QS_LAYOUT_COMPONENTS_H

/* Component IDs are positive, and a zero parent denotes a singleton.
 * All representation decisions connected by an ABI edge must agree. */
static inline int dependency_root(int *parents, int slot) {
    int root = slot;
    if (!parents[root]) parents[root] = root;
    while (parents[root] != root) root = parents[root];
    while (slot != root) {
        int next = parents[slot];
        parents[slot] = root;
        slot = next;
    }
    return root;
}

static inline void link_dependency(int *parents, int first, int second) {
    int a = dependency_root(parents, first), b = dependency_root(parents, second);
    if (a < b) parents[b] = a;
    else parents[a] = b;
}

#endif
