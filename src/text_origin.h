#ifndef QS_TEXT_ORIGIN_H
#define QS_TEXT_ORIGIN_H

#include <stdbool.h>

typedef struct {
    int parent;
    bool defined, whole, blocked, result;
} TextOrigin;

static inline int text_origin_root(TextOrigin *origins, int slot) {
    while (origins[slot].parent != slot) {
        int parent = origins[slot].parent;
        origins[slot].parent = origins[parent].parent;
        slot = parent;
    }
    return slot;
}

static inline void text_origin_link(TextOrigin *origins, int left, int right) {
    int a = text_origin_root(origins, left), b = text_origin_root(origins, right);
    if (a < b) origins[b].parent = a;
    else origins[a].parent = b;
}

static inline void text_origin_mark(TextOrigin *origins, int slot) {
    origins[text_origin_root(origins, slot)].whole = true;
}

static inline bool text_origin_marked(TextOrigin *origins, int slot) {
    return origins[text_origin_root(origins, slot)].whole;
}

static inline void text_origin_finish(TextOrigin *origins, int slots) {
    for (int j = 1; j < slots; ++j) {
        TextOrigin *root = origins + text_origin_root(origins, j);
        root->whole |= origins[j].whole;
        root->result |= origins[j].result;
        root->blocked |= origins[j].blocked || !origins[j].defined;
    }
}

static inline bool text_origin_whole(TextOrigin *origins, int slot) {
    TextOrigin *root = origins + text_origin_root(origins, slot);
    return root->whole && !root->blocked;
}

#endif
