#include "links.h"
#include "context.h"
#include "query.h"

static Field *link_field(Record *r, Token *name, Record *target, bool local) {
    int j = lookup_field(r, name);
    if (j < 0) error(name, "unknown link field '%s'", name->text);
    Field *field = r->fields + j;
    if (local && field->inverse) error(name, "field '%s' already has a reciprocal link", name->text);
    if (field->type != (POINTER_TYPE | OPTIONAL_POINTER | target->type))
        error(name, "a link of %s requires a %s *? field", r->name->text, target->name->text);
    return field;
}

void layout_links(Record *r) {
    if (!r->plain || r->destroyers || r->constructor || r->dynamic || r->base || r->invariants || r->method_count ||
        r->constrained || r->has_subclass || r->application)
        unsupported(r->name, "links on a constrained or opaque type");
    for (LinkPair *pair = r->links; pair; pair = pair->next) {
        Record *peer = pair->peer ? pair->peer : r;
        Field *left = link_field(r, pair->left, peer, true);
        Field *right = link_field(peer, pair->right, r, peer == r);
        if (left == right) error(pair->right, "a reciprocal pair requires two distinct fields");
        left->inverse = (unsigned)(right - peer->fields) + 1;
        if (peer == r) right->inverse = (unsigned)(left - r->fields) + 1;
    }
    unsigned count = 0;
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        Type t = field.type;
        if (field.inverse) continue;
        if (pointer_type(t)) error(field.name, "a node pointer must be part of a reciprocal link");
        if (owned_type(t) && !field.shape && !view_list(t) && !row_record(t)) {
            ++count;
            continue;
        }
        if (field.shape || (!integer(t) && !floating(t) && unqualified(t) != BOOL))
            unsupported(field.name, "a non-scalar payload in a linked node");
    }
    if (!count) return;
    NodeLayout *layout = allocate(node_layout_bytes(count));
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        if (!owned_type(field.type)) continue;
        if (field.byte_offset > UINT16_MAX) error(field.name, "node field offset exceeds 65535");
        layout->fields[layout->count++] = (uint16_t)field.byte_offset;
    }
    r->links->owned = layout;
}

static uint64_t access_info(Field field) {
    Type type = field.inverse ? U64 : field.type;
    return ((uint64_t)field.byte_offset << 8) | type;
}

static uint64_t link_info(Field field) {
    Record *peer = linked_pointer(field.type);
    value_slots(peer->type);
    Field inverse = peer->fields[field.inverse - 1];
    return field.byte_offset | ((uint64_t)inverse.byte_offset << 32);
}

static void write_node(Check *s, Token *site, Ref address, Field field, Ref input) {
    check_pointer(s, site, address);
    change_node(s, site, address);
    if (owned_type(field.type)) {
        change_node_storage(s, site, address);
        emit(s, site, NODE_WRITE_VALUE, 0, address.slot, input.slot, field.byte_offset);
        return;
    }
    if (!field.inverse) {
        emit(s, site, NODE_STORE, 0, address.slot, input.slot, access_info(field));
        return;
    }
    check_pointer(s, site, input);
    compatible_nodes(site, address, input);
    change_node(s, site, input);
    emit(s, site, NODE_LINK, 0, address.slot, input.slot, link_info(field));
}

Ref allocate_node(Check *s, Node *n) {
    Token *site = n->token;
    if (pure_clause(s) || s->unevaluated || s->comptime_budget)
        error(site, "new requires an executable body");
    Record *r = find_record(s->module, n->name);
    if (!r || !r->links) error(n->name, "expected a struct with reciprocal links");
    if (private_name(r->name) && r->module != s->module) error(site, "private node type");
    value_slots(r->type);
    Ref *items = allocate((size_t)r->count * sizeof(*items));
    int index = 0;
    for (Node *arg = n->a; arg; arg = arg->next, ++index) {
        if (arg->a->kind == SPREAD) unsupported(arg->token, "spreading into a linked node");
        int j = arg->name ? lookup_field(r, arg->name) : index;
        if (j < 0) error(arg->token, "unknown node field");
        if (j >= r->count) error(arg->token, "too many node initializers");
        if (items[j].type) error(arg->token, "duplicate node initializer");
        Field field = r->fields[j];
        if (private_name(field.name) && field.scope != s->module) error(site, "private node field");
        if (arg->name && s->program->querying)
            query_reference(s->program, s->instance, arg->name, field.name, field.type);
        Ref input = value(s, arg->a, field.type);
        items[j] = snapshot(s, arg->token, input, false);
    }
    for (int j = 0; j < r->count; ++j)
        if (!items[j].type && !r->fields[j].inverse)
            error(site, "missing initializer for '%s'", r->fields[j].name->text);
    Pool *pool = NULL;
    int anchor = n->b ? pool_anchor(s, n, r, &pool) : node_anchor(s, site, r->links->owned != NULL);
    Ref result = reference(slots(s, site, 1), POINTER_TYPE | r->type);
    Instruction *op = emit(s, site, pool ? POOL_NEW : NODE_NEW, result.slot, anchor, 0, r->bytes);
    op->node_layout = r->links->owned;
    fallible(s, op, ERROR);
    result = make_link(s, site, result, NULL, true, false);
    if (pool) enter_pool_node(s, site, pool, result.pointer->node);
    for (int j = 0; j < r->count; ++j) {
        if (!items[j].type) continue;
        write_node(s, site, result, r->fields[j], items[j]);
    }
    return result;
}

static Field accessed_field(Check *s, Node *n, Ref address) {
    Record *r = linked_pointer(address.type);
    if (n->kind != FIELD || n->a->kind != DEREFERENCE)
        error(n->token, "a linked node cannot be copied or moved by value");
    if ((address.type & OPTIONAL_POINTER) && !link_present(s, address))
        error(n->token, "a nullable node pointer must be checked against none before access");
    int index = lookup_field(r, n->name);
    if (index < 0) error(n->name, "unknown node field");
    return r->fields[index];
}

Ref link_read(Check *s, Node *n, Ref address) {
    Field field = accessed_field(s, n, address);
    Ref result = reference(slots(s, n->token, 1), field.type);
    if (owned_type(field.type)) {
        emit(s, n->token, NODE_READ_VALUE, result.slot, address.slot, 0, field.byte_offset);
        return result;
    }
    emit(s, n->token, NODE_LOAD, result.slot, address.slot, 0, access_info(field));
    if (!field.inverse) return result;
    result.type |= address.type & CONST_POINTER;
    return make_link(s, n->token, result, address.pointer, false, false);
}

void link_write(Check *s, Node *n, Ref address) {
    Field field = accessed_field(s, n->a, address);
    if (field.inverse && n->kind == UPDATE) error(n->token, "a link requires a pointer assignment");
    Ref old = n->kind == UPDATE ? link_read(s, n->a, address) : reference(0, field.type);
    Ref input = assign_operand(s, n, old);
    write_node(s, n->token, address, field, input);
}

Ref free_node(Check *s, Node *n) {
    Token *site = n->token;
    if (!n->b || n->b->name || n->b->next) error(site, "free expects one node pointer");
    Ref address = value(s, n->b->a, UNKNOWN);
    Record *r = linked_pointer(address.type);
    if (!r) error(site, "free requires a pointer to an allocated node");
    if ((address.type & OPTIONAL_POINTER) && !link_present(s, address))
        error(site, "a nullable node pointer must be checked against none before free");
    change_node(s, site, address);
    end_node(s, site, address, false);
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        if (field.inverse) emit(s, site, NODE_LINK, 0, address.slot, 0, link_info(field));
    }
    emit(s, site, NODE_FREE, 0, address.slot, 0, r->links->owned != NULL);
    return reference(0, VOID);
}

static void lifetime(Instruction **slot, Opcode op, int anchor, Token *site, bool owned) {
    Instruction *change = allocate(sizeof(*change));
    *change = (Instruction){.op = op, .token = site, .dst = anchor, .imm = owned, .next = *slot};
    *slot = change;
}

void close_nodes(Check *s) {
    Instance *i = s->instance;
    LinkGraph *graph = i->pointers->links;
    if (graph && graph->pools) check_pool_outputs(s);
    if (!graph || (!graph->anchor && !graph->regions)) return;
    if (graph->anchor) lifetime(&i->first, OPEN_NODES, graph->anchor, i->function->name, graph->owned);
    for (LinkRegion *r = graph->regions; r; r = r->next)
        if (!r->guard) lifetime(&i->first, OPEN_NODES, r->anchor, i->function->name, r->owned);
    for (Instruction **slot = &i->first; *slot;) {
        Instruction *op = *slot;
        if (op->tail) error(op->token, "become cannot bypass linked node cleanup");
        if (op->op == FINISH) {
            if (graph->anchor) lifetime(slot, CLOSE_NODES, graph->anchor, op->token, graph->owned);
            for (LinkRegion *r = graph->regions; r; r = r->next)
                if (!r->guard) lifetime(slot, CLOSE_NODES, r->anchor, op->token, r->owned);
        }
        if (op->op == ENTER_SCOPE || op->op == EXIT_SCOPE) {
            for (LinkRegion *r = graph->regions; r; r = r->next) {
                if (op->dst != r->guard) continue;
                if (op->op == ENTER_SCOPE) lifetime(&op->next, OPEN_NODES, r->anchor, op->token, r->owned);
                else lifetime(slot, CLOSE_NODES, r->anchor, op->token, r->owned);
            }
        }
        slot = &op->next;
    }
}
