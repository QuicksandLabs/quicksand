#include "runtime.h"

typedef struct NodeBlock {
    void *previous;
    uintptr_t next;
} NodeBlock;

typedef struct StoredNode {
    NodeBlock block;
    const NodeLayout *layout;
    void (*dispose)(struct StoredNode *);
} StoredNode;

_Static_assert(sizeof(NodeBlock) == 16 && sizeof(StoredNode) == 32, "node payload alignment");

static void prepend(void *head, NodeBlock *block) {
    uintptr_t first = (uintptr_t)block;
    __builtin_memcpy(&block->next, head, sizeof(block->next));
    block->previous = head;
    if (block->next) ((NodeBlock *)block->next)->previous = &block->next;
    __builtin_memcpy(head, &first, sizeof(first));
}

static void unlink_block(NodeBlock *block) {
    if (block->next) ((NodeBlock *)block->next)->previous = block->previous;
    __builtin_memcpy(block->previous, &block->next, sizeof(block->next));
    reclaim((Allocation *)(void *)((unsigned char *)(void *)block - sizeof(Allocation)));
}

static int close_nodes(State *s, void *out, void *payload) {
    Value *head = payload;
    (void)s;
    (void)out;
    while (head->bits) unlink_block((NodeBlock *)(uintptr_t)head->bits);
    while (head->length) {
        StoredNode *node = (StoredNode *)(uintptr_t)head->length;
        node->dispose(node);
    }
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
    prepend(&anchor[1].bits, block);
    __builtin_memset(block + 1, 0, bytes);
    *dst = number((uintptr_t)(block + 1));
    return OK;
}

void rt_node_free(State *s, Value *unused, Value *address) {
    (void)s;
    (void)unused;
    NodeBlock *block = (NodeBlock *)(void *)(uintptr_t)(address->bits - sizeof(NodeBlock));
    unlink_block(block);
}

int rt_pool_new(State *s, Value *dst, Value *owner, Value *unused, unsigned bytes) {
    return rt_node_new(s, dst, (Value *)(uintptr_t)owner->bits, unused, bytes);
}

void rt_arena_reset(State *s, Value *unused, Value *owner) {
    Value *anchor = (Value *)(uintptr_t)owner->bits;
    close_nodes(s, unused, anchor + 1);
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

int rt_node_new_owned(State *s, Value *dst, Value *anchor, const NodeLayout *layout, unsigned bytes) {
    Allocation *allocation = acquire(s, sizeof(StoredNode) + bytes);
    if (!allocation) return failure(s, E_MEMORY);
    StoredNode *node = (StoredNode *)(void *)allocation->data;
    prepend(&anchor[1].length, &node->block);
    node->layout = layout;
    node->dispose = dispose_node;
    __builtin_memset(node + 1, 0, bytes);
    *dst = number((uintptr_t)(node + 1));
    return OK;
}

int rt_pool_new_owned(State *s, Value *dst, Value *owner, const NodeLayout *layout, unsigned bytes) {
    return rt_node_new_owned(s, dst, (Value *)(uintptr_t)owner->bits, layout, bytes);
}

void rt_node_free_owned(State *s, Value *unused, Value *address) {
    (void)s;
    (void)unused;
    StoredNode *node = (StoredNode *)(void *)(uintptr_t)(address->bits - sizeof(StoredNode));
    dispose_node(node);
}

void rt_node_read(State *s, Value *dst, Value *address, Value *unused, unsigned offset) {
    (void)s;
    (void)unused;
    const unsigned char *data = (const unsigned char *)(uintptr_t)address->bits;
    replace(dst, retain(read_field(data + offset)));
}

void rt_node_write(State *s, Value *unused, Value *address, Value *src, unsigned offset) {
    (void)s;
    (void)unused;
    unsigned char *data = (unsigned char *)(uintptr_t)address->bits + offset;
    Value item = retain(*src), previous = read_field(data);
    __builtin_memcpy(data, &item, sizeof(item));
    release(previous);
}
