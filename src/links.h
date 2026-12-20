#ifndef QS_LINKS_H
#define QS_LINKS_H

#include "pointers.h"

typedef struct LinkOrigin {
    struct LinkOrigin *next;
    Variable *binding;
    Record *record;
    int marker, allocation;
    unsigned parameter, epoch, region;
    bool local, unknown, empty, cursor;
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
} LinkRegion;

typedef struct LinkGraph {
    LinkOrigin *origins;
    LinkRegion *regions;
    int anchor;
    uint64_t released;
    bool release_any;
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
void compatible_nodes(Token *site, Ref a, Ref b);
int node_anchor(Check *s, Token *site);
void link_call(Check *s, Token *site, Instance *target, Ref *arguments);
void close_nodes(Check *s);

#endif
