#ifndef QS_NODE_CHAIN_H
#define QS_NODE_CHAIN_H

#include <stddef.h>

typedef struct NodeBlock {
    struct NodeBlock **previous;
    struct NodeBlock *next;
} NodeBlock;

_Static_assert(sizeof(NodeBlock) == 16, "native node chain layout");

static inline void node_chain_prepend(NodeBlock **head, NodeBlock *block) {
    block->next = *head;
    block->previous = head;
    if (block->next) block->next->previous = &block->next;
    *head = block;
}

static inline void node_chain_remove(NodeBlock *block) {
    if (block->next) block->next->previous = block->previous;
    *block->previous = block->next;
}

#endif
