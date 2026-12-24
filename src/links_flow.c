#include "links.h"
#include "context.h"

LinkGraph *link_graph(Check *s) {
    PointerSummary *info = pointer_info(s);
    if (!info->links) info->links = allocate(sizeof(LinkGraph));
    return info->links;
}

int node_anchor(Check *s, Token *site, bool owned) {
    LinkGraph *graph = link_graph(s);
    int guard = region_owner(s);
    if (guard) {
        for (LinkRegion *r = graph->regions; r; r = r->next)
            if (!r->named && r->guard == guard) {
                r->owned |= owned;
                return r->anchor;
            }
        LinkRegion *region = allocate(sizeof(*region));
        *region = (LinkRegion){.next = graph->regions, .guard = guard, .anchor = slots(s, site, 1), .owned = owned};
        graph->regions = region;
        return region->anchor;
    }
    if (!graph->anchor) graph->anchor = slots(s, site, 1);
    graph->owned |= owned;
    return graph->anchor;
}

static LinkOrigin *origin(Check *s, Token *site, Ref value, Variable *binding) {
    LinkGraph *graph = link_graph(s);
    LinkOrigin *item = allocate(sizeof(*item));
    item->binding = binding;
    item->record = linked_pointer(value.type);
    item->marker = binding && binding->parameter ? binding->ref.slot : slots(s, site, 1);
    item->next = graph->origins;
    graph->origins = item;
    if (!binding || !binding->parameter) emit(s, site, WRITE_BINDING, item->marker, 0, 0, 0);
    return item;
}

static bool same_domain(LinkOrigin *a, LinkOrigin *b) {
    return a->local == b->local && a->region == b->region && a->pool == b->pool;
}

static LinkOrigin *domain(Token *site, Pointer *p) {
    LinkOrigin *first = NULL;
    if (!p) error(site, "cannot determine this node pointer's lifetime");
    for (; p; p = p->next) {
        if (!p->node) error(site, "expected a linked node pointer");
        if (p->node->empty) continue;
        if (first && !same_domain(first, p->node))
            error(site, "node pointers from different lifetimes cannot be combined");
        first = p->node;
    }
    return first;
}

void compatible_nodes(Token *site, Ref a, Ref b) {
    LinkOrigin *x = domain(site, a.pointer);
    LinkOrigin *y = domain(site, b.pointer);
    if (x && y && !same_domain(x, y))
        error(site, "a link cannot outlive its node allocation, use the same pool");
}

void track_link(Check *s, Variable *var, unsigned parameter) {
    if (var->ref.type & RESTRICT_POINTER) unsupported(var->name, "restrict on a linked graph");
    LinkOrigin *item = origin(s, var->name, var->ref, var);
    item->parameter = parameter + 1;
    include_pointer(&var->ref.pointer, (Pointer){.root = var, .node = item, .parameter = parameter + 1});
    remember_pointer(s, var->name, var->ref.slot, var->ref.pointer);
}

static void inherit(LinkOrigin *out, LinkOrigin *source) {
    if (!source) return;
    out->local = source->local;
    out->pool = source->pool;
    out->region = source->region;
    out->empty = false;
}

Ref make_link(Check *s, Token *site, Ref result, Pointer *parent, bool fresh, bool empty) {
    Variable *root = allocate(sizeof(*root));
    root->ref = result;
    root->name = site;
    LinkOrigin *item = origin(s, site, result, NULL);
    item->empty = empty;
    if (fresh) {
        item->local = true;
        item->allocation = result.slot;
        item->region = (unsigned)region_boundary(s);
    } else if (parent) {
        inherit(item, domain(site, parent));
        item->unknown = true;
    }
    include_pointer(&result.pointer, (Pointer){.root = root, .node = item});
    remember_pointer(s, site, result.slot, result.pointer);
    return result;
}

Ref empty_link(Check *s, Token *site, Type type) {
    Ref zero = constant(s, site, U64, 0);
    return make_link(s, site, reference(zero.slot, type | OPTIONAL_POINTER), NULL, false, true);
}

void bind_link(Check *s, Token *site, Variable *var, Ref source) {
    if (var->ref.type & RESTRICT_POINTER) unsupported(site, "restrict on a linked graph");
    LinkOrigin *from = domain(site, source.pointer);
    if (from && from->region && (unsigned)var->ref.slot < from->region)
        error(site, "a node pointer cannot escape its allocator");
    if (from && from->pool && !from->pool->parameter && var->ref.slot < from->pool->owner->ref.slot)
        error(site, "a node pointer cannot outlive its pool");
    Pointer *old = var->ref.pointer;
    LinkOrigin *item = old && old->node && old->node->binding == var ? old->node : NULL;
    if (item) {
        if (!item->cursor) error(site, "only a nullable node cursor can be reassigned");
        if (from && !same_domain(from, item) && !(item->unbound && s->rebind_borrows))
            error(site, "a node cursor cannot change allocation lifetimes");
        item->unbound = false;
        inherit(item, from);
        ++item->epoch;
        for (LinkGuard *g = s->link_guards; g; g = g->previous)
            if (g->proof && (g->a == item || g->b == item))
                emit(s, site, MOVE_BINDING, g->proof, 0, 0, 0);
        emit(s, site, WRITE_BINDING, item->marker, 0, 0, 0);
        return;
    }
    item = origin(s, site, var->ref, var);
    item->cursor = !var->immutable && (var->ref.type & OPTIONAL_POINTER);
    item->empty = !from && !item->cursor;
    if (!from && item->cursor) {
        item->unbound = true;
        item->local = true;
        item->region = (unsigned)region_boundary(s);
    }
    inherit(item, from);
    if (item->cursor || source.pointer->next || (from && from->unknown)) item->unknown = true;
    else if (from) {
        item->allocation = from->allocation;
        item->parameter = from->parameter;
    }
    var->ref.pointer = NULL;
    include_pointer(&var->ref.pointer, (Pointer){.root = var, .node = item, .parameter = item->parameter});
    remember_pointer(s, site, var->ref.slot, var->ref.pointer);
}

void observe_link(Check *s, Token *site, Pointer *p) {
    if (p->node->pool && p->node->pool->owner->expired)
        error(site, "a node pointer cannot outlive its pool");
    emit(s, site, READ_BINDING, 0, p->node->marker, 0, LINK_USE);
}

static LinkOrigin *identified(Check *s, Node *n) {
    if (n->kind != IDENT) return NULL;
    Variable *v = lookup(s, n->token, false);
    if (!v || !linked_pointer(v->ref.type)) return NULL;
    Pointer *p = v->ref.pointer;
    return p && !p->next ? p->node : NULL;
}

void link_refinement(Check *s, Node *condition, bool yes) {
    if (!condition || !s->instance->pointers || !s->instance->pointers->links) return;
    if (condition->kind == BINARY && is(condition->token, yes ? "&&" : "||")) {
        link_refinement(s, condition->a, yes);
        link_refinement(s, condition->b, yes);
        return;
    }
    if (condition->kind != CHAIN || condition->b->next || condition->b->mode != (yes ? NE : EQ)) return;
    Node *x = condition->a, *y = condition->b->a;
    if (is(x->token, "none")) {
        x = y;
        y = condition->a;
    }
    LinkOrigin *left = identified(s, x);
    LinkOrigin *right = identified(s, y);
    if (!left || (!right && (y->kind != LITERAL || !is(y->token, "none")))) return;
    LinkGuard *guard = allocate(sizeof(*guard));
    *guard = (LinkGuard){s->link_guards, left, right, left->epoch, right ? right->epoch : 0, 0};
    if (left->cursor || (right && right->cursor)) {
        guard->proof = slots(s, condition->token, 1);
        emit(s, condition->token, WRITE_BINDING, guard->proof, 0, 0, 0);
    }
    s->link_guards = guard;
}

static bool distinguished(Check *s, LinkOrigin *a, LinkOrigin *b) {
    for (LinkGuard *g = s->link_guards; g; g = g->previous) {
        if (g->left != g->a->epoch || (g->b && g->right != g->b->epoch)) continue;
        if ((g->a == a && g->b == b) || (g->a == b && g->b == a)) {
            if (g->proof) emit(s, g->a->binding->name, READ_BINDING, 0, g->proof, 0, LINK_GUARD);
            return true;
        }
    }
    return false;
}

bool link_present(Check *s, Ref value) {
    return value.pointer && !value.pointer->next && distinguished(s, value.pointer->node, NULL);
}

void change_node(Check *s, Token *site, Ref address) {
    if (address.type & CONST_POINTER) error(site, "cannot change a node through a const pointer");
    if (pure_clause(s) || s->comptime_budget) error(site, "node changes require an executable body");
    for (Pointer *p = address.pointer; p; p = p->next) {
        LinkOrigin *item = p->node;
        if (!item || item->empty || item->local) continue;
        if (item->pool && item->pool->parameter)
            pointer_info(s)->writes |= UINT64_C(1) << (item->pool->parameter - 1);
        if (item->parameter) pointer_info(s)->writes |= UINT64_C(1) << (item->parameter - 1);
        else {
            for (int j = 0; j < s->instance->function->count; ++j)
                if (linked_pointer(s->instance->args[j])) pointer_info(s)->writes |= UINT64_C(1) << j;
        }
    }
}

void change_node_storage(Check *s, Token *site, Ref address) {
    for (Pointer *p = address.pointer; p; p = p->next) {
        LinkOrigin *item = p->node;
        if (!item || item->empty) continue;
        int boundary = region_boundary(s);
        if (boundary && item->region != (unsigned)boundary)
            error(site, "scoped storage may escape through a node field");
        if (!item->local) link_graph(s)->stores_owned = true;
    }
}

void release_links(Check *s, Token *site, Ref address, bool any, bool paired) {
    LinkGraph *graph = link_graph(s);
    for (Pointer *p = address.pointer; p; p = p->next) {
        LinkOrigin *released = p->node;
        if (!released) error(site, "unknown node origin");
        if (released->empty) continue;
        bool group = any || released->unknown;
        if (released->pool) release_member(s, site, released, paired, any);
        if (!released->local && (!released->pool || released->parameter)) {
            if (group || !released->parameter) graph->release_any = true;
            else graph->released |= UINT64_C(1) << (released->parameter - 1);
        }
        for (LinkOrigin *other = graph->origins; other; other = other->next) {
            if (other->empty || (!any && other->record != released->record) || !same_domain(other, released))
                continue;
            if (!any && distinguished(s, released, other)) continue;
            if (!group && released->allocation && other->allocation && released->allocation != other->allocation)
                continue;
            emit(s, site, MOVE_BINDING, other->marker, 0, 0, 0);
        }
    }
}

void end_node(Check *s, Token *site, Ref address, bool any) {
    release_links(s, site, address, any, false);
}

void link_call(Check *s, Token *site, Instance *target, Ref *arguments) {
    LinkGraph *graph = target->pointers ? target->pointers->links : NULL;
    if (graph && graph->pools) pool_call(s, site, target, arguments);
    Ref first = {0};
    for (int j = 0; j < target->function->count; ++j) {
        Ref arg = arguments[j];
        if (!linked_pointer(arg.type)) continue;
        if (!graph || target->active) error(site, "cannot determine which nodes this call frees");
        if (first.type) {
            compatible_nodes(site, first, arg);
            if ((first.type ^ arg.type) & CONST_POINTER)
                error(site, "cannot prove read-only and writable node graphs disjoint");
        } else if (domain(site, arg.pointer)) first = arg;
        uint64_t bit = UINT64_C(1) << j;
        if (target->pointers->writes & bit) {
            change_node(s, site, arg);
            if (graph->stores_owned) change_node_storage(s, site, arg);
            if (s->handler) {
                LinkOrigin *source = domain(site, arg.pointer);
                for (LinkOrigin *other = link_graph(s)->origins; source && other; other = other->next)
                    if (other->binding && !other->binding->expired &&
                        same_domain(source, other)) capture_receiver(s, other->binding);
            }
        }
        if (graph->release_any || (graph->released & bit)) {
            bool paired = false;
            for (LinkOrigin *item = graph->origins; item; item = item->next)
                if (item->parameter == (unsigned)j + 1 && item->pool) paired = true;
            release_links(s, site, arg, graph->release_any, paired);
        }
    }
}
