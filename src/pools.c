#include "links.h"
#include "context.h"
#include "query.h"
#include <string.h>

Type pool_type(Program *program, Token *site, Record *node) {
    for (PoolLayout *p = program->pool_types; p; p = p->next)
        if (p->node == node) return p->record->type;
    Token *name = allocate(sizeof(*name));
    *name = *site;
    name->text = node ? format("pool(%s)", node->name->text) : slice("arena", 5);
    name->length = strlen(name->text);
    Record *r = new_record(NULL, name);
    r->defined = true;
    r->count = r->slots = 1;
    r->alignment = r->bytes = 8;
    r->fields = allocate(sizeof(Field));
    r->fields->type = U64;
    r->flat = &r->fields->type;
    r->pool = allocate(sizeof(PoolLayout));
    *r->pool = (PoolLayout){.record = r, .node = node, .next = program->pool_types};
    program->pool_types = r->pool;
    return r->type;
}

bool member_type(PoolLayout *layout, Record *node) {
    if (!layout->owner || layout->node == node) return layout->node == node;
    Record *r = layout->record;
    for (int j = layout->slot + 1; j < r->count; ++j) {
        PoolLayout *field = pool_layout(r->fields[j].type);
        if (field && field->node == node) return true;
    }
    return false;
}

void layout_pool(Record *r) {
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        PoolLayout *pool = pool_layout(field.type);
        if (!pool) continue;
        if (pool->owner || !pool->node || !r->module || r->tuple || r->tag_type ||
            r->links || r->invariants || r->destroyers || r->method_count || r->constrained ||
            r->constructor || r->application || r->base || r->dynamic || r->has_subclass)
            unsupported(field.name ? field.name : r->name, "a pool embedded in this owner");
        if (!pool->node->links) error(field.name, "a node pool requires a type with reciprocal links");
        if (r->pool) continue;
        r->pool = allocate(sizeof(PoolLayout));
        *r->pool = (PoolLayout){.record = r, .node = pool->node, .slot = j, .owner = true};
    }
    if (!r->pool) return;
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        if (pool_layout(field.type)) continue;
        Record *node = linked_pointer(field.type);
        if (!node || field.type != (POINTER_TYPE | OPTIONAL_POINTER | node->type) ||
            !member_type(r->pool, node))
            error(field.name, "a pool owner field must be a nullable pointer into its own pool");
        r->pool->has_heads = true;
    }
}

static Pool *register_pool(Check *s, PoolLayout *layout, Variable *owner, unsigned parameter) {
    LinkGraph *graph = link_graph(s);
    Pool *pool = allocate(sizeof(*pool));
    *pool = (Pool){.layout = layout, .owner = owner, .parameter = parameter,
                   .region = (unsigned)region_boundary(s), .next = graph->pools};
    graph->pools = pool;
    return pool;
}

Pool *pool_place(Check *s, Token *site, Ref base) {
    Variable *owner = NULL;
    if (pointer_type(base.type)) {
        Pointer *ref = base.pointer;
        if (!ref || ref->next || ref->element || ref->field || ref->low || ref->high)
            error(site, "a pool requires an unambiguous owner");
        owner = ref->root;
    }
    for (Pool *p = link_graph(s)->pools; p; p = p->next) {
        if (owner ? p->owner == owner : p->owner->ref.slot == base.slot) {
            if (p->owner->expired) error(site, "pool owner has left scope");
            return p;
        }
    }
    error(site, "cannot determine the lifetime of this pool");
}

void pool_parameter(Check *s, Variable *var, unsigned index) {
    Type type = var->ref.type;
    if (type & (RESTRICT_POINTER | OPTIONAL_POINTER | INDEX_POINTER))
        unsupported(var->name, "a pool parameter with this pointer qualifier");
    PoolLayout *layout = pool_pointer(type);
    if (!layout->owner) unsupported(var->name, "a borrowed standalone pool");
    for (Pool *p = link_graph(s)->pools; p; p = p->next) {
        for (int j = layout->slot; j < layout->record->count; ++j) {
            PoolLayout *field = pool_layout(layout->record->fields[j].type);
            if (field && member_type(p->layout, field->node))
                error(var->name, "cannot distinguish two owner parameters for the same node type");
        }
    }
    register_pool(s, layout, var, index + 1);
}

static PoolLayout *initializer(Check *s, Node *call) {
    Token *name = call->a->token;
    bool typed = is(name, "pool"), arena = is(name, "arena");
    if (!typed && !arena && !s->program->pool_types) return NULL;
    Record *container = find_record(s->module, name);
    if (container) {
        if (!container->pool) return NULL;
        if (private_name(container->name) && container->module != s->module) error(name, "private pool owner");
        if (call->b) error(name, "pool fields start empty");
        if (s->program->querying) name->record_use = true;
        return container->pool;
    }
    if ((!typed && !arena) || resolve(s->module, name)) return NULL;
    Record *node = NULL;
    Node *args = call->b;
    if (typed) {
        if (!args || args->name || args->next || args->a->kind != IDENT) return NULL;
        node = find_record(s->module, args->a->token);
        if (!node) return NULL;
        if (!node->links) error(name, "a node pool requires a type with reciprocal links");
        if (private_name(node->name) && node->module != s->module) error(name, "private node type");
        if (s->program->querying) args->a->token->record_use = true;
    } else if (args) error(name, "arena takes no arguments");
    return pool_layout(pool_type(s->program, name, node));
}

bool bind_pool(Check *s, Node *n, Type declared) {
    PoolLayout *layout = initializer(s, n->b);
    if (!layout) return false;
    Token *name = n->a->token;
    if (s->jumps) unsupported(name, "pool declarations in blocks with jumps");
    if (n->name || n->row_layout || n->bound || n->kind != ASSIGN || n->mode == 3 ||
        s->comptime_budget || pure_clause(s))
        error(name, "a pool needs an ordinary local declaration");
    Record *r = layout->record;
    if (declared && declared != r->type) error(name, "expected a %s pool owner", record_name(r));
    int width = value_slots(r->type);
    Ref base = reference(slots(s, name, width), r->type);
    Variable *owner = declare(s, name, base, n->mode == 1);
    Pool *pool = register_pool(s, layout, owner, 0);
    LinkGraph *graph = link_graph(s);
    int anchor = slots(s, name, 1);
    LinkRegion *region = allocate(sizeof(*region));
    if (layout->node) value_slots(layout->node->type);
    bool owned = layout->node && layout->node->links->owned;
    if (layout->owner)
        for (int j = layout->slot + 1; j < r->count; ++j) {
            PoolLayout *field = pool_layout(r->fields[j].type);
            if (field) {
                value_slots(field->node->type);
                if (field->node->links->owned) owned = true;
            }
        }
    *region = (LinkRegion){.next = graph->regions, .guard = region_owner(s), .anchor = anchor,
                           .named = true, .owned = owned};
    pool->anchor_region = region;
    graph->regions = region;
    int handle = base.slot + layout->slot;
    emit(s, name, POINTER_ADDRESS, handle, anchor, 0, U64);
    if (s->loop) emit(s, name, ARENA_RESET, 0, handle, 0, 0);
    if (layout->owner) {
        if (layout->has_heads) {
            pool->markers = slots(s, name, width);
            pool->empty = slots(s, name, width);
        }
        for (int j = 0; j < width; ++j) {
            if (j == layout->slot) continue;
            if (pool_layout(r->fields[j].type)) {
                emit(s, name, COPY, base.slot + j, handle, 0, U64);
                continue;
            }
            emit(s, name, CONSTANT, base.slot + j, 0, 0, 0);
            emit(s, name, WRITE_BINDING, pool->markers + j, 0, 0, 0);
            emit(s, name, WRITE_BINDING, pool->empty + j, 0, 0, 0);
        }
    }
    emit(s, name, WRITE_BINDING, base.slot, 0, 0, 0);
    return true;
}

static void mutate_owner(Check *s, Token *site, Pool *pool, Ref base) {
    if (pure_clause(s) || s->comptime_budget) error(site, "pool mutation requires an executable body");
    if (pointer_type(base.type) && (base.type & CONST_POINTER))
        error(site, "cannot write through a const pool pointer");
    if (pool->parameter) pointer_info(s)->writes |= UINT64_C(1) << (pool->parameter - 1);
    else {
        writable(s, pool->owner, site, true);
        emit(s, site, MUTATE_BINDING, pool->owner->ref.slot, 0, 0, 0);
    }
}

static int load_slot(Check *s, Token *site, Ref base, int offset) {
    if (!pointer_type(base.type)) return base.slot + offset;
    int dst = slots(s, site, 1);
    emit(s, site, POINTER_LOAD, dst, base.slot, 0, offset);
    keep_pointer(s, site, base);
    return dst;
}

int pool_anchor(Check *s, Node *n, Record *node, Pool **out) {
    Node *path = n->b;
    Node *root = path->kind == FIELD ? path->a : path;
    Ref base;
    if (root->kind == IDENT) base = lookup(s, root->token, true)->ref;
    else if (root->kind == DEREFERENCE) base = value(s, root->a, UNKNOWN);
    else error(root->token, "expected a named pool or pool field");
    PoolLayout *layout = root->kind == DEREFERENCE ? pool_pointer(base.type) : pool_layout(base.type);
    if (!layout) error(root->token, "expected a typed pool or arena");
    int slot = layout->slot;
    if (layout->owner) {
        if (path->kind != FIELD) error(path->token, "select a pool field of the owner");
        Ref field = field_value(s, reference(0, layout->record->type), path->name);
        slot = field.slot;
        layout = pool_layout(field.type);
        if (!layout) error(path->name, "expected a pool field");
    } else if (path->kind == FIELD) error(path->name, "a standalone pool has no fields");
    if (layout->node && layout->node != node) error(n->name, "node type does not match its pool");
    Pool *pool = pool_place(s, path->token, base);
    if (pool->region != (unsigned)region_boundary(s))
        error(path->token, "cannot change the allocator of a live pool");
    mutate_owner(s, path->token, pool, base);
    if (pool->anchor_region && node->links->owned) pool->anchor_region->owned = true;
    *out = pool;
    return load_slot(s, path->token, base, slot);
}

static Ref owner_field(Check *s, Node *n, Pool *pool) {
    PoolLayout *layout = pool->layout;
    if (n->kind != FIELD || !layout->owner) error(n->token, "a pool owner cannot be copied by value");
    Ref field = field_value(s, reference(0, layout->record->type), n->name);
    if (pool_layout(field.type)) error(n->name, "a pool field can only be used for allocation");
    return field;
}

Ref pool_read(Check *s, Node *n, Ref base) {
    Token *site = n->token;
    Pool *pool = pool_place(s, site, base);
    Ref field = owner_field(s, n, pool);
    emit(s, site, READ_BINDING, 0, pool->markers + field.slot, 0, LINK_HEAD);
    int slot = load_slot(s, site, base, field.slot);
    if (!pointer_type(base.type)) {
        int copy = slots(s, site, 1);
        emit(s, site, COPY, copy, slot, 0, U64);
        slot = copy;
    }
    Type type = field.type | (pointer_type(base.type) ? base.type & CONST_POINTER : 0);
    Ref value = make_link(s, site, reference(slot, type), NULL, false, false);
    LinkOrigin *item = value.pointer->node;
    item->unknown = true;
    item->local = !pool->parameter;
    item->region = pool->region;
    item->pool = pool;
    return value;
}

void pool_write(Check *s, Node *n, Ref base) {
    Token *site = n->token;
    Pool *pool = pool_place(s, site, base);
    Ref field = owner_field(s, n->a, pool);
    if (n->kind != ASSIGN) error(site, "a pool owner field requires a pointer assignment");
    Ref input = value(s, n->b, field.type);
    for (Pointer *p = input.pointer; p; p = p->next)
        if (!p->node || (!p->node->empty && p->node->pool != pool))
            error(site, "this node does not belong to the owner's pool");
    mutate_owner(s, site, pool, base);
    if (pointer_type(base.type)) {
        check_pointer(s, site, base);
        emit(s, site, POINTER_STORE, 0, base.slot, input.slot, field.slot);
    } else emit(s, site, COPY, base.slot + field.slot, input.slot, 0, U64);
    record_head(s, n, pool, field.slot, input);
}

Ref reset_arena(Check *s, Node *n, Variable *var) {
    Token *site = n->name;
    Pool *pool = pool_place(s, site, var->ref);
    if (pool->layout->node || !is(site, "reset") || n->b)
        error(site, "only an arena supports reset() without arguments");
    lookup(s, var->name, true);
    mutate_owner(s, site, pool, var->ref);
    invalidate_pool(s, site, pool);
    emit(s, site, ARENA_RESET, 0, var->ref.slot, 0, 0);
    return reference(0, VOID);
}

void drop_pool(Check *s, Token *site, Variable *var) {
    PoolLayout *layout = pool_layout(var->ref.type);
    if (layout && !var->parameter) emit(s, site, ARENA_RESET, 0, var->ref.slot + layout->slot, 0, 0);
}
