#ifndef QS_DUTY_LAYOUT_H
#define QS_DUTY_LAYOUT_H

#include <stdint.h>
#include <stddef.h>

enum { DUTY_WORDS = 3, NODE_ANCHOR_WORDS = 5, WORK_SCOPE_WORDS = 4 };

struct State;
struct NodeBlock;
typedef int (*CleanupEntry)(struct State *, void *, void *);

typedef struct Duty {
    struct Duty *next;
    void *payload;
    CleanupEntry cleanup;
} Duty;

typedef struct {
    Duty duty;
    struct NodeBlock *plain, *owned;
} NodeAnchor;

_Static_assert(sizeof(Duty) == DUTY_WORDS * sizeof(uint64_t) && offsetof(Duty, next) == 0 &&
               offsetof(Duty, payload) == 8 && offsetof(Duty, cleanup) == 16, "native duty layout");
_Static_assert(sizeof(NodeAnchor) == NODE_ANCHOR_WORDS * sizeof(uint64_t), "native node anchor layout");

static inline void duty_track(Duty **head, Duty *node, void *payload, CleanupEntry cleanup) {
    *node = (Duty){.next = *head, .payload = payload, .cleanup = cleanup};
    *head = node;
}

static inline void duty_consume(Duty **head, Duty *node) {
    Duty **link = head;
    while (*link && *link != node) link = &(*link)->next;
    if (*link) *link = node->next;
    *node = (Duty){0};
}

static inline Duty duty_pop(Duty **head) {
    Duty item = **head;
    *head = item.next;
    return item;
}

#endif
