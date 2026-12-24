#ifndef QS_TEXT_ORIGIN_H
#define QS_TEXT_ORIGIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

/* Classifications are accumulated only after the component graph is
 * complete, so any nonliteral definition of a member disqualifies the
 * entire component from the immutable static-storage proof. */
enum { LITERAL_TEXT_ORIGIN = 1, OTHER_TEXT_ORIGIN = 2, EXTERNAL_TEXT_ORIGIN = 4 };

static inline void text_origin_classify(TextOrigin *origins, unsigned char *kinds, int slot, unsigned char kind) {
    kinds[text_origin_root(origins, slot)] |= kind;
}

static inline bool text_origin_literal(TextOrigin *origins, const unsigned char *kinds, int slot) {
    return kinds[text_origin_root(origins, slot)] == LITERAL_TEXT_ORIGIN;
}

static inline void text_origin_block(TextOrigin *origins, int slot) {
    origins[text_origin_root(origins, slot)].blocked = true;
}

static inline bool text_origin_literal_available(TextOrigin *origins, const unsigned char *kinds, int slot) {
    int root = text_origin_root(origins, slot);
    return kinds[root] == LITERAL_TEXT_ORIGIN && !origins[root].blocked;
}

/* A static parameter claim is an intersection over every incoming
 * edge. Non-direct edges prove no immortal origins; no incoming edge
 * must not admit the vacuous intersection. */
static inline uint64_t static_argument_intersection(uint64_t current, uint64_t literal, bool direct) {
    return direct ? current & literal : 0;
}

static inline uint64_t static_argument_finish(uint64_t current, bool seen) {
    return seen ? current : 0;
}

/* The caller graph counts every incoming edge exactly once. */
static inline bool static_argument_arrived(size_t *pending) {
    return --*pending == 0;
}

static inline bool text_origin_external(TextOrigin *origins, const unsigned char *kinds, int slot) {
    unsigned char kind = kinds[text_origin_root(origins, slot)];
    return (kind & EXTERNAL_TEXT_ORIGIN) && !(kind & OTHER_TEXT_ORIGIN);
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
