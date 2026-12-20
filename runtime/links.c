#include "runtime.h"

typedef struct NodeBlock {
    uintptr_t *previous, next;
    unsigned char fields[];
} NodeBlock;

static void unlink_block(NodeBlock *block) {
    if (block->next) ((NodeBlock *)block->next)->previous = block->previous;
    *block->previous = block->next;
    reclaim((Allocation *)(void *)((unsigned char *)(void *)block - sizeof(Allocation)));
}

static int close_nodes(State *s, Value *out, Value *head) {
    (void)s;
    (void)out;
    while (head->bits) unlink_block((NodeBlock *)(uintptr_t)head->bits);
    return OK;
}

void rt_nodes_open(State *s, Value *anchor) {
    anchor[1] = (Value){0};
    rt_track(s, anchor, anchor + 1, close_nodes);
}

void rt_nodes_close(State *s, Value *anchor) {
    rt_consume(s, anchor);
    close_nodes(s, NULL, anchor + 1);
}

int rt_node_new(State *s, Value *dst, Value *anchor, Value *unused, unsigned bytes) {
    (void)unused;
    Allocation *allocation = acquire(s, sizeof(NodeBlock) + bytes);
    if (!allocation) return failure(s, E_MEMORY);
    NodeBlock *block = (NodeBlock *)(void *)allocation->data;
    NodeBlock *front = (NodeBlock *)(uintptr_t)anchor[1].bits;
    *block = (NodeBlock){&anchor[1].bits, (uintptr_t)front};
    if (front) front->previous = &block->next;
    anchor[1].bits = (uintptr_t)block;
    __builtin_memset(block->fields, 0, bytes);
    *dst = number((uintptr_t)block->fields);
    return OK;
}

void rt_node_free(State *s, Value *unused, Value *address) {
    (void)s;
    (void)unused;
    NodeBlock *block = (NodeBlock *)(void *)(uintptr_t)(address->bits - sizeof(NodeBlock));
    unlink_block(block);
}
