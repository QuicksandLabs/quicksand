#ifndef QS_PRODUCT_PACKET_H
#define QS_PRODUCT_PACKET_H

#include "compiler.h"

/* A direct internal ABI can flatten an ordinary product into its leaves.
 * Every child must have the same transparent layout contract. Dynamic
 * dispatch, tagged payloads, custom destruction and inline storage require
 * separate ABIs rather than reinterpreting the leaves. A target supplies
 * the types with a native leaf representation. */
static inline Record *product_packet_record_mode(Type type, bool (*leaf)(Type), bool borrowed) {
    if (vector_type(type) || pointer_type(type)) return NULL;
    Record *r = record(type);
    if (!r || !r->count || !r->flat || r->slots <= 0 || r->slots > MAX_ARGS || r->tag_type ||
        r->base || r->has_subclass || r->dynamic || r->view_of || r->view || r->capability ||
        r->destroyers || r->worker || r->task || r->callable || r->inline_sizes || (r->borrows && !borrowed) ||
        r->links || r->pool || r->view_capture)
        return NULL;
    for (int j = 0; j < r->count; ++j) {
        Type field = r->fields[j].type;
        if (!leaf(field) && !product_packet_record_mode(field, leaf, borrowed)) return NULL;
    }
    for (int j = 0; j < r->slots; ++j)
        if (!leaf(r->flat[j])) return NULL;
    return r;
}

static inline Record *product_packet_record(Type type, bool (*leaf)(Type)) {
    return product_packet_record_mode(type, leaf, false);
}

#endif
