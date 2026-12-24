#include "runtime.h"

typedef struct NodeBlock {
    uintptr_t *previous;
    uintptr_t next;
} NodeBlock;

typedef struct StoredNode {
    NodeBlock block;
    const NodeLayout *layout;
    void (*dispose)(struct StoredNode *);
} StoredNode;

_Static_assert(sizeof(NodeBlock) == 16 && sizeof(StoredNode) == 32, "node payload alignment");

static void prepend(uintptr_t *head, NodeBlock *block) {
    block->next = *head;
    block->previous = head;
    if (block->next) ((NodeBlock *)block->next)->previous = &block->next;
    *head = (uintptr_t)block;
}

static void unlink_block(NodeBlock *block) {
    if (block->next) ((NodeBlock *)block->next)->previous = block->previous;
    *block->previous = block->next;
    reclaim((Allocation *)(void *)((unsigned char *)(void *)block - sizeof(Allocation)));
}

static int close_nodes(State *s, void *out, void *payload) {
    NodeAnchor *head = payload;
    (void)s;
    (void)out;
    while (head->plain) unlink_block((NodeBlock *)(uintptr_t)head->plain);
    while (head->owned) {
        StoredNode *node = (StoredNode *)(uintptr_t)head->owned;
        node->dispose(node);
    }
    return OK;
}

void rt_nodes_open(State *s, NodeAnchor *anchor) {
    anchor->plain = anchor->owned = 0;
    rt_track(s, &anchor->duty, anchor, close_nodes);
}

void rt_nodes_close(State *s, NodeAnchor *anchor) {
    rt_consume(s, &anchor->duty);
    close_nodes(s, NULL, anchor);
}

ScalarNumber rt_node_new(State *s, NodeAnchor *anchor, unsigned bytes) {
    Allocation *allocation = acquire(s, sizeof(NodeBlock) + bytes);
    if (!allocation) {
        failure(s, E_MEMORY);
        return (ScalarNumber){.reason = E_MEMORY};
    }
    NodeBlock *block = (NodeBlock *)(void *)allocation->data;
    prepend(&anchor->plain, block);
    __builtin_memset(block + 1, 0, bytes);
    return (ScalarNumber){.bits = (uintptr_t)(block + 1)};
}

void rt_node_free(State *s, uintptr_t address) {
    (void)s;
    NodeBlock *block = (NodeBlock *)(void *)(address - sizeof(NodeBlock));
    unlink_block(block);
}

void rt_arena_reset(State *s, NodeAnchor *anchor) {
    close_nodes(s, NULL, anchor);
}

static Value read_field(const unsigned char *data) {
    Value value;
    __builtin_memcpy(&value, data, sizeof(value));
    return value;
}

static void dispose_node(StoredNode *node) {
    unsigned char *data = (unsigned char *)(node + 1);
    for (unsigned i = 0; i < node->layout->count; ++i)
        release(read_field(data + node->layout->fields[i]));
    unlink_block(&node->block);
}

ScalarNumber rt_node_new_owned(State *s, NodeAnchor *anchor, const NodeLayout *layout, unsigned bytes) {
    Allocation *allocation = acquire(s, sizeof(StoredNode) + bytes);
    if (!allocation) {
        failure(s, E_MEMORY);
        return (ScalarNumber){.reason = E_MEMORY};
    }
    StoredNode *node = (StoredNode *)(void *)allocation->data;
    prepend(&anchor->owned, &node->block);
    node->layout = layout;
    node->dispose = dispose_node;
    __builtin_memset(node + 1, 0, bytes);
    return (ScalarNumber){.bits = (uintptr_t)(node + 1)};
}

void rt_node_free_owned(State *s, uintptr_t address) {
    (void)s;
    StoredNode *node = (StoredNode *)(void *)(address - sizeof(StoredNode));
    dispose_node(node);
}

void rt_node_read(State *s, Value *dst, uintptr_t address, unsigned offset) {
    (void)s;
    const unsigned char *data = (const unsigned char *)address;
    replace(dst, retain(read_field(data + offset)));
}

void rt_node_write(State *s, uintptr_t address, Value *src, unsigned offset) {
    (void)s;
    unsigned char *data = (unsigned char *)address + offset;
    Value item = retain(*src), previous = read_field(data);
    __builtin_memcpy(data, &item, sizeof(item));
    release(previous);
}
