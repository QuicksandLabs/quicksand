#include "links.h"
#include "context.h"
#include "query.h"

static Field *link_field(Record *r, Token *name) {
    int j = lookup_field(r, name);
    if (j < 0) error(name, "unknown link field '%s'", name->text);
    Field *field = r->fields + j;
    if (field->inverse) error(name, "field '%s' already has a reciprocal link", name->text);
    if (field->type != (POINTER_TYPE | OPTIONAL_POINTER | r->type))
        error(name, "a link of %s requires a %s *? field", r->name->text, r->name->text);
    return field;
}

void layout_links(Record *r) {
    if (r->destroyers || r->constructor || r->dynamic || r->base || r->invariants || r->method_count ||
        r->constrained || r->has_subclass || r->application)
        unsupported(r->name, "links on a constrained or opaque type");
    for (LinkPair *pair = r->links; pair; pair = pair->next) {
        Field *left = link_field(r, pair->left);
        Field *right = link_field(r, pair->right);
        if (left == right) error(pair->right, "a reciprocal pair requires two distinct fields");
        left->inverse = (unsigned)(right - r->fields) + 1;
        right->inverse = (unsigned)(left - r->fields) + 1;
    }
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        Type t = field.type;
        if (field.inverse) continue;
        if (pointer_type(t)) error(field.name, "a node pointer must be part of a reciprocal link");
        if (field.shape || (!integer(t) && !floating(t) && unqualified(t) != BOOL))
            unsupported(field.name, "a non-scalar payload in a linked node");
    }
}

static uint64_t access_info(Field field) {
    Type type = field.inverse ? U64 : field.type;
    return ((uint64_t)field.byte_offset << 8) | type;
}

static uint64_t link_info(Record *r, Field field) {
    Field inverse = r->fields[field.inverse - 1];
    return field.byte_offset | ((uint64_t)inverse.byte_offset << 32);
}

static void write_node(Check *s, Token *site, Ref address, Field field, Ref input) {
    Record *r = linked_pointer(address.type);
    check_pointer(s, site, address);
    change_node(s, site, address);
    if (!field.inverse) {
        emit(s, site, NODE_STORE, 0, address.slot, input.slot, access_info(field));
        return;
    }
    check_pointer(s, site, input);
    compatible_nodes(site, address, input);
    change_node(s, site, input);
    emit(s, site, NODE_LINK, 0, address.slot, input.slot, link_info(r, field));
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
    int anchor = node_anchor(s, site);
    Ref result = reference(slots(s, site, 1), POINTER_TYPE | r->type);
    fallible(s, emit(s, site, NODE_NEW, result.slot, anchor, 0, r->bytes), ERROR);
    result = make_link(s, site, result, NULL, true, false);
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
        if (field.inverse) emit(s, site, NODE_LINK, 0, address.slot, 0, link_info(r, field));
    }
    emit(s, site, NODE_FREE, 0, address.slot, 0, 0);
    return reference(0, VOID);
}

static Instruction *lifetime(Instruction **slot, Opcode op, int anchor, Token *site) {
    Instruction *change = allocate(sizeof(*change));
    *change = (Instruction){.op = op, .token = site, .dst = anchor, .next = *slot};
    *slot = change;
    return change;
}

void close_nodes(Check *s) {
    Instance *i = s->instance;
    LinkGraph *graph = i->pointers->links;
    if (!graph || (!graph->anchor && !graph->regions)) return;
    if (graph->anchor) lifetime(&i->first, OPEN_NODES, graph->anchor, i->function->name);
    for (Instruction **slot = &i->first; *slot;) {
        Instruction *op = *slot;
        if (op->tail) error(op->token, "become cannot bypass linked node cleanup");
        if (op->op == FINISH && graph->anchor)
            lifetime(slot, CLOSE_NODES, graph->anchor, op->token);
        if (op->op == ENTER_SCOPE || op->op == EXIT_SCOPE) {
            for (LinkRegion *r = graph->regions; r; r = r->next) {
                if (op->dst != r->guard) continue;
                if (op->op == ENTER_SCOPE) op = lifetime(&op->next, OPEN_NODES, r->anchor, op->token);
                else lifetime(slot, CLOSE_NODES, r->anchor, op->token);
                break;
            }
        }
        slot = &op->next;
    }
}
