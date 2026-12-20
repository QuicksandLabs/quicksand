#include "links.h"
#include "context.h"

static Record *head_type(Pool *pool, int slot) {
    return linked_pointer(pool->layout->record->fields[slot].type);
}

static HeadProof *known_relation(Pool *p, LinkOrigin *node) {
    if (!node || node->pool != p || node->unknown || (!node->parameter && !node->allocation)) return NULL;
    for (HeadProof *proof = p->proofs; proof; proof = proof->next)
        if (proof->parameter == node->parameter && proof->allocation == node->allocation) return proof;
    return NULL;
}

static void create_relation(Check *s, Token *site, Pool *pool, LinkOrigin *node) {
    if (!pool->layout->has_heads) return;
    int width = pool->layout->record->count;
    HeadProof *proof = allocate(sizeof(*proof));
    *proof = (HeadProof){pool->proofs, node->allocation, slots(s, site, width), node->parameter};
    pool->proofs = proof;
    for (int j = 0; j < width; ++j) {
        if (!head_type(pool, j)) continue;
        emit(s, site, node->allocation ? WRITE_BINDING : MOVE_BINDING, proof->first + j, 0, 0, 0);
    }
}

void pool_parameters(Check *s) {
    LinkGraph *graph = link_graph(s);
    for (Pool *pool = graph->pools; pool; pool = pool->next) {
        Token *site = pool->owner->name;
        if (pool->layout->has_heads) {
            int width = pool->layout->record->count;
            pool->markers = slots(s, site, width);
            pool->empty = slots(s, site, width);
            for (int j = 0; j < width; ++j)
                if (head_type(pool, j)) emit(s, site, MOVE_BINDING, pool->empty + j, 0, 0, 0);
        }
        for (LinkOrigin *item = graph->origins; item; item = item->next) {
            if (!item->parameter || !member_type(pool->layout, item->record)) continue;
            item->pool = pool;
            create_relation(s, site, pool, item);
        }
    }
}

void enter_pool_node(Check *s, Token *site, Pool *pool, LinkOrigin *item) {
    item->local = !pool->parameter;
    item->pool = pool;
    item->region = pool->region;
    create_relation(s, site, pool, item);
}

void invalidate_pool(Check *s, Token *site, Pool *pool) {
    for (LinkOrigin *item = link_graph(s)->origins; item; item = item->next)
        if (item->pool == pool) emit(s, site, MOVE_BINDING, item->marker, 0, 0, 0);
    if (pool->parameter) pool->released = true;
}

static LinkOrigin *binding_origin(Check *s, Node *n) {
    if (n->kind != IDENT) return NULL;
    Variable *v = lookup(s, n->token, false);
    if (!v || !linked_pointer(v->ref.type)) return NULL;
    Pointer *ref = v->ref.pointer;
    return ref && !ref->next ? ref->node : NULL;
}

static bool conditional_exclusion(Check *s, Node *n, Pool *pool, HeadProof *proof) {
    if (n->kind != CONDITIONAL || n->b->kind != CHAIN || n->b->b->next) return false;
    Node *pair = n->b->b;
    if (pair->mode != EQ && pair->mode != NE) return false;
    Node *keep = pair->mode == NE ? n->a : n->c;
    Node *other = pair->mode == NE ? n->c : n->a;
    if (other->kind != LITERAL || !is(other->token, "none")) return false;
    LinkOrigin *kept = binding_origin(s, keep);
    LinkOrigin *x = binding_origin(s, n->b->a), *y = binding_origin(s, pair->a);
    return kept && ((kept == x && known_relation(pool, y) == proof) ||
                    (kept == y && known_relation(pool, x) == proof));
}

static bool distinct_sources(HeadProof *proof, Ref input) {
    if (!input.pointer) return false;
    for (Pointer *ref = input.pointer; ref; ref = ref->next) {
        LinkOrigin *item = ref->node;
        if (item->empty) continue;
        if (item->unknown || (!item->parameter && !item->allocation)) return false;
        if (item->allocation == proof->allocation) return false;
    }
    return true;
}

void record_head(Check *s, Node *n, Pool *pool, int slot, Ref input) {
    Token *site = n->token;
    emit(s, site, WRITE_BINDING, pool->markers + slot, 0, 0, 0);
    bool empty = input.pointer != NULL;
    for (Pointer *p = input.pointer; p; p = p->next) empty &= p->node->empty;
    emit(s, site, empty ? WRITE_BINDING : MOVE_BINDING, pool->empty + slot, 0, 0, 0);
    for (HeadProof *proof = pool->proofs; proof; proof = proof->next) {
        bool distinct = distinct_sources(proof, input) || conditional_exclusion(s, n->b, pool, proof);
        emit(s, site, distinct ? WRITE_BINDING : MOVE_BINDING, proof->first + slot, 0, 0, 0);
    }
}

void pool_branch(Check *s, Node *condition, bool yes) {
    if (!link_graph(s)->pools || condition->kind != CHAIN || condition->b->next ||
        condition->b->mode != (yes ? NE : EQ)) return;
    Node *head = condition->a, *node = condition->b->a;
    if (node->kind == FIELD) {
        head = node;
        node = condition->a;
    }
    if (head->kind != FIELD) return;
    LinkOrigin *origin = binding_origin(s, node);
    if (!origin || !origin->pool) return;
    Pool *pool = origin->pool;
    HeadProof *proof = known_relation(pool, origin);
    if (!proof) return;
    Node *base = head->a->kind == DEREFERENCE ? head->a->a : head->a;
    if (base->kind != IDENT) return;
    Variable *owner = lookup(s, base->token, false);
    if (owner != pool->owner) return;
    int slot = lookup_field(pool->layout->record, head->name);
    if (slot < 0 || head_type(pool, slot) != origin->record) return;
    emit(s, condition->token, WRITE_BINDING, proof->first + slot, 0, 0, 0);
}

void release_member(Check *s, Token *site, LinkOrigin *item, bool paired, bool any) {
    Pool *pool = item->pool;
    if (!pool->layout->node) error(site, "an arena frees its nodes together, use reset()");
    if (pool->parameter) {
        pointer_info(s)->writes |= UINT64_C(1) << (pool->parameter - 1);
        if (any || item->unknown || (!item->allocation && !item->parameter)) pool->released = true;
    }
    if (paired || !pool->layout->has_heads) return;
    pool->verify = true;
    HeadProof *proof = any ? NULL : known_relation(pool, item);
    for (int j = 0; j < pool->layout->record->count; ++j) {
        Record *type = head_type(pool, j);
        if (!type || (!any && item->record != type)) continue;
        int relation = proof ? proof->first : pool->empty;
        emit(s, site, MOVE_BINDING, pool->markers + j, relation + j, 0, LINK_HEAD);
    }
}

static void pass_owner(Check *s, Token *site, Pool *pool, bool writable) {
    if (pool->region != (unsigned)region_boundary(s))
        error(site, "a pool must be used under the allocator that created it");
    if (writable && s->handler) {
        for (LinkOrigin *item = link_graph(s)->origins; item; item = item->next)
            if (item->pool == pool && item->binding && !item->binding->expired)
                capture_receiver(s, item->binding);
    }
    if (!pool->layout->has_heads) return;
    for (int j = 0; j < pool->layout->record->count; ++j) {
        if (!head_type(pool, j)) continue;
        emit(s, site, READ_BINDING, 0, pool->markers + j, 0, LINK_HEAD);
        if (!writable) continue;
        emit(s, site, MOVE_BINDING, pool->empty + j, 0, 0, 0);
        for (HeadProof *proof = pool->proofs; proof; proof = proof->next)
            emit(s, site, MOVE_BINDING, proof->first + j, 0, 0, 0);
    }
}

void pool_call(Check *s, Token *site, Instance *target, Ref *arguments) {
    LinkGraph *callee = target->pointers->links;
    for (Pool *formal = callee->pools; formal; formal = formal->next) {
        if (!formal->parameter) continue;
        if (target->active) error(site, "cannot determine which pool nodes this recursive call frees");
        unsigned index = formal->parameter - 1;
        Pool *actual = pool_place(s, site, arguments[index]);
        pass_owner(s, site, actual, (target->pointers->writes & (UINT64_C(1) << index)) != 0);
        for (LinkOrigin *item = callee->origins; item; item = item->next) {
            if (!item->parameter || item->pool != formal) continue;
            Ref arg = arguments[item->parameter - 1];
            if ((arg.type ^ arguments[index].type) & CONST_POINTER)
                error(site, "cannot prove read-only and writable node graphs disjoint");
            for (Pointer *ref = arg.pointer; ref; ref = ref->next)
                if (!ref->node || (!ref->node->empty && ref->node->pool != actual))
                    error(site, "node and owner arguments must refer to the same pool");
        }
        if (formal->released) invalidate_pool(s, site, actual);
    }
}

void check_pool_outputs(Check *s) {
    LinkGraph *graph = link_graph(s);
    for (Pool *pool = graph->pools; pool; pool = pool->next) {
        if (!pool->verify) continue;
        for (Instruction **slot = &s->instance->first; *slot;) {
            Instruction *op = *slot;
            if (op->op == FINISH || (!op->target && (op->op == PROPAGATE || op->op == INVOKE ||
                op->op == FAIL || op->reasons))) {
                for (int j = 0; j < pool->layout->record->count; ++j) {
                    if (!head_type(pool, j)) continue;
                    Instruction *read = allocate(sizeof(*read));
                    *read = (Instruction){.op = READ_BINDING, .token = op->token, .imm = LINK_HEAD,
                                          .a = pool->markers + j, .next = *slot};
                    *slot = read;
                }
            }
            slot = &op->next;
        }
    }
}
