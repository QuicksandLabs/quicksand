#ifndef QS_LINKS_H
#define QS_LINKS_H

#include "pointers.h"

typedef struct PoolLayout {
    struct PoolLayout *next;
    Record *record, *node;
    int slot;
    bool owner, has_heads;
} PoolLayout;

typedef struct HeadProof {
    struct HeadProof *next;
    int allocation, first;
    unsigned parameter;
} HeadProof;

typedef struct Pool {
    struct Pool *next;
    PoolLayout *layout;
    Variable *owner;
    HeadProof *proofs;
    struct LinkRegion *anchor_region;
    unsigned parameter, region;
    int markers, empty;
    bool released, verify;
} Pool;

typedef struct LinkOrigin {
    struct LinkOrigin *next;
    Variable *binding;
    Record *record;
    Pool *pool;
    int marker, allocation;
    unsigned parameter, epoch, region;
    bool local, unknown, empty, cursor, unbound;
} LinkOrigin;

typedef struct LinkGuard {
    struct LinkGuard *previous;
    LinkOrigin *a, *b;
    unsigned left, right;
    int proof;
} LinkGuard;

typedef struct LinkRegion {
    struct LinkRegion *next;
    int guard, anchor;
    bool named, owned;
} LinkRegion;

typedef struct LinkGraph {
    LinkOrigin *origins;
    LinkRegion *regions;
    Pool *pools;
    int anchor;
    uint64_t released;
    bool release_any, stores_owned, owned;
} LinkGraph;

void layout_links(Record *r);
void track_link(Check *s, Variable *var, unsigned parameter);
void bind_link(Check *s, Token *site, Variable *var, Ref source);
void observe_link(Check *s, Token *site, Pointer *p);
void link_refinement(Check *s, Node *condition, bool yes);
bool link_present(Check *s, Ref value);
Ref empty_link(Check *s, Token *site, Type type);
Ref make_link(Check *s, Token *site, Ref result, Pointer *parent, bool fresh, bool empty);
Ref allocate_node(Check *s, Node *n);
Ref link_read(Check *s, Node *n, Ref address);
void link_write(Check *s, Node *n, Ref address);
Ref free_node(Check *s, Node *n);
void end_node(Check *s, Token *site, Ref address, bool any);
void change_node(Check *s, Token *site, Ref address);
void change_node_storage(Check *s, Token *site, Ref address);
void compatible_nodes(Token *site, Ref a, Ref b);
int node_anchor(Check *s, Token *site, bool owned);
void link_call(Check *s, Token *site, Instance *target, Ref *arguments);
void close_nodes(Check *s);
LinkGraph *link_graph(Check *s);
void layout_pool(Record *r);
bool member_type(PoolLayout *layout, Record *node);
void pool_parameter(Check *s, Variable *var, unsigned index);
void pool_parameters(Check *s);
Pool *pool_place(Check *s, Token *site, Ref base);
void record_head(Check *s, Node *n, Pool *pool, int slot, Ref input);
void invalidate_pool(Check *s, Token *site, Pool *pool);
void drop_pool(Check *s, Token *site, Variable *var);
bool bind_pool(Check *s, Node *n, Type declared);
int pool_anchor(Check *s, Node *n, Record *node, Pool **pool);
void enter_pool_node(Check *s, Token *site, Pool *pool, LinkOrigin *item);
Ref pool_read(Check *s, Node *n, Ref base);
void pool_write(Check *s, Node *n, Ref base);
Ref reset_arena(Check *s, Node *n, Variable *var);
void pool_branch(Check *s, Node *condition, bool yes);
void release_member(Check *s, Token *site, LinkOrigin *item, bool paired, bool any);
void release_links(Check *s, Token *site, Ref address, bool any, bool paired);
void pool_call(Check *s, Token *site, Instance *target, Ref *arguments);
void check_pool_outputs(Check *s);

static inline PoolLayout *pool_layout(Type type) {
    Record *r = type >= 256 ? record(type) : NULL;
    return r ? r->pool : NULL;
}

static inline PoolLayout *pool_pointer(Type type) {
    return pointer_type(type) ? pool_layout(pointee(type)) : NULL;
}

#endif
