#include "pages.h"
#include "node_chain.h"

typedef struct StoredNode {
    NodeBlock block;
    const NodeLayout *layout;
} StoredNode;

_Static_assert(sizeof(StoredNode) == 24, "node payload alignment");

static void unlink_block(NodeBlock *block) {
    node_chain_remove(block);
    reclaim_unique(allocation_of_payload(block));
}

static int close_plain_nodes(State *s, void *out, void *payload) {
    NodeAnchor *head = payload;
    (void)s;
    (void)out;
    while (head->plain) unlink_block(head->plain);
    return OK;
}

void rt_nodes_open(State *s, NodeAnchor *anchor) {
    anchor->plain = anchor->owned = NULL;
    rt_track(s, &anchor->duty, anchor, close_plain_nodes);
}

void rt_nodes_close(State *s, NodeAnchor *anchor) {
    CleanupEntry cleanup = anchor->duty.cleanup;
    rt_consume(s, &anchor->duty);
    cleanup(s, NULL, anchor);
}

ScalarNumber rt_node_new(State *s, NodeAnchor *anchor, unsigned bytes) {
    Allocation *allocation = acquire_unique(s, sizeof(NodeBlock) + bytes);
    if (!allocation) {
        failure(s, E_MEMORY);
        return (ScalarNumber){.reason = E_MEMORY};
    }
    NodeBlock *block = (NodeBlock *)(void *)allocation->data;
    node_chain_prepend(&anchor->plain, block);
    __builtin_memset(block + 1, 0, bytes);
    return (ScalarNumber){.bits = (uintptr_t)(block + 1)};
}

void rt_node_free(State *s, uintptr_t address) {
    (void)s;
    NodeBlock *block = (NodeBlock *)(void *)(address - sizeof(NodeBlock));
    unlink_block(block);
}

void rt_arena_reset(State *s, NodeAnchor *anchor) {
    anchor->duty.cleanup(s, NULL, anchor);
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

static int close_owned_nodes(State *s, void *out, void *payload) {
    NodeAnchor *head = payload;
    close_plain_nodes(s, out, payload);
    while (head->owned) dispose_node((StoredNode *)head->owned);
    return OK;
}

void rt_nodes_open_owned(State *s, NodeAnchor *anchor) {
    anchor->plain = anchor->owned = NULL;
    rt_track(s, &anchor->duty, anchor, close_owned_nodes);
}

ScalarNumber rt_node_new_owned(State *s, NodeAnchor *anchor, const NodeLayout *layout, unsigned bytes) {
    Allocation *allocation = acquire_unique(s, sizeof(StoredNode) + bytes);
    if (!allocation) {
        failure(s, E_MEMORY);
        return (ScalarNumber){.reason = E_MEMORY};
    }
    StoredNode *node = (StoredNode *)(void *)allocation->data;
    node_chain_prepend(&anchor->owned, &node->block);
    node->layout = layout;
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
