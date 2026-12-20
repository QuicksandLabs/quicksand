#include "check.h"

static Instruction *copy_result(Instruction *finish, int dst, int src, Type type) {
    Instruction *copy = allocate(sizeof(Instruction));
    *copy = (Instruction){
        .op = COPY, .token = finish->token, .profile = finish->profile, .encoding = finish->encoding,
        .dst = dst, .a = src, .imm = type, .next = finish
    };
    return copy;
}

void transfer_receiver(Check *s) {
    Instance *i = s->instance;
    i->refresh_receiver = false;
    if (!s->receiver->changed) {
        i->receiver_result = UNKNOWN;
        return;
    }
    Ref receiver = s->receiver->ref;
    Token *name = i->function->name;
    if (s->receiver->immutable || receiver.type != i->args[0])
        error(name, "a mutating method requires a writable receiver");
    if (linear(i->result)) unsupported(name, "a linear result from a mutating method");
    if (borrowed_record(receiver.type)) unsupported(name, "mutating a receiver with borrowed pointer fields");
    i->refresh_receiver = !i->receiver_result && record(receiver.type)->constrained;
    int slot = receiver.slot;
    if (i->result == VOID) i->receiver_result = receiver.type;
    else if (i->result == NEVER) i->receiver_result = NEVER;
    else {
        Field fields[2] = {{.type = i->result}, {.type = receiver.type}};
        i->receiver_result = tuple_type(name, fields, 2);
        slot = slots(s, name, value_slots(i->receiver_result));
    }
    for (Instruction **link = &i->first; *link; link = &(*link)->next) {
        Instruction *op = *link;
        if (op->tail) error(op->token, "become cannot bypass receiver completion");
        if (op->op != FINISH) continue;
        if (i->result != VOID) {
            int dst = slot + value_slots(i->result);
            Instruction *value = copy_result(op, slot, op->a, i->result);
            value->next = copy_result(op, dst, receiver.slot, receiver.type);
            *link = value;
            link = &value->next->next;
        }
        op->a = slot;
        op->imm = i->receiver_result;
    }
}

static Variable *owner_of(Variable *v) {
    if (v->path && v->path->root) v = v->path->root;
    while (v->owner) v = v->owner;
    return v;
}

static void receivers(Check *s, ReceiverRange *range, Node *n, int depth) {
    if (depth > 2 * MAX_DEPTH) error(n->token, "expression nesting too deep");
    if (s->instance->function->addresses && (n->kind == CALL || n->kind == METHOD)) {
        range->first = 1;
        range->past = MAX_SLOTS;
        return;
    }
    if (n->kind == METHOD) {
        Node *base = n->a;
        while (base->kind == FIELD || base->kind == INDEX) base = base->a;
        Variable *v = base->kind == IDENT ? lookup(s, base->token, false) : NULL;
        if (v) v = owner_of(v);
        if (v && record(v->ref.type)) {
            int first = v->collection ? v->collection : v->ref.slot;
            int end = first + (v->collection ? 1 : value_slots(v->ref.type));
            if (first < range->first) range->first = first;
            if (end > range->past) range->past = end;
        }
    }
    Node *elements[] = {n->a, n->b, n->c, n->d};
    for (unsigned j = 0; j < 4; ++j)
        for (Node *item = elements[j]; item; item = item->next)
            receivers(s, range, item, depth + 1);
}

Ref preserve_operand(Check *s, Token *site, Ref value, Node *next) {
    if ((!s->mutable_records && !s->instance->function->addresses) || !value.slot || value.known) return value;
    ReceiverRange local = {.expression = next};
    ReceiverRange *range = s->receivers.expression ? &s->receivers : &local;
    if (!range->expression) return value;
    if (!range->first) {
        range->first = MAX_SLOTS;
        receivers(s, range, range->expression, 0);
    }
    if (value.slot >= range->first && value.slot < range->past)
        return snapshot(s, site, value, false);
    return value;
}

void capture_receiver(Check *s, Variable *root) {
    if (!s->handler) return;
    Variable *owner = owner_of(root);
    ReceiverWrite *write = allocate(sizeof(*write));
    *write = (ReceiverWrite){s->writes, owner->collection ? owner->collection : owner->ref.slot};
    s->writes = write;
}

static Variable *argument_owner(Check *s, int slot) {
    for (Variable *v = s->vars; v; v = v->next)
        if (slot >= v->ref.slot && slot - v->ref.slot < value_slots(v->ref.type))
            return v;
    return NULL;
}

static void check_arguments(Check *s, Variable *root, Instruction *address, Instruction *call,
                            uint16_t *origins) {
    Variable *owner = owner_of(root);
    int first = owner->collection ? owner->collection : owner->ref.slot;
    int past = first + (owner->collection ? 1 : value_slots(owner->ref.type));
    for (Instruction *op = address ? address->next : s->instance->first; op && op != call; op = op->next) {
        if ((op->op == MUTATE_BINDING || op->op == WRITE_BINDING || op->op == MOVE_BINDING) &&
            op->dst >= first && op->dst < past)
            error(op->token, "cannot change a receiver while evaluating its arguments");
    }
    Instance *callee = call->callee;
    for (int j = value_slots(callee->args[0]) + 1; origins && j <= callee->arguments; ++j) {
        if (origins[j] >= first && origins[j] < past)
            error(call->token, "argument aliases the mutating receiver, use copy");
    }
    capture_receiver(s, root);
}

static ListPlace row_place(Check *s, Node *base, int slot, bool *unpacked) {
    Token *site = base->token;
    if (base->kind == INDEX && row_record(stored_type(s, base->a))) {
        ListPlace place = list_place(s, base->a, LIST_ASSIGN);
        if (place.target.slot == slot) return place;
    } else if (base->kind == IDENT) {
        Variable *var = lookup(s, site, false);
        if (var && var->collection == slot && row_record(var->collection_type)) {
            writable(s, var, site, true);
            *unpacked = var->column != 0;
            if (var->path) {
                ListPlace place = *var->path;
                place.borrowed = place.root->borrowed;
                writable(s, place.root, site, false);
                return place;
            }
            return (ListPlace){.root = var, .base = slot, .borrowed = var->borrowed,
                               .target = reference(slot, var->collection_type)};
        }
    }
    error(site, "a mutating method requires a stored row");
}

static void update_row(Check *s, Node *n, Ref actual, Ref result, Instruction *address,
                       Instruction *call, uint16_t *origins) {
    Node *base = n->a;
    Token *site = n->name, *path[MAX_DEPTH];
    int depth = 0;
    while (base->kind == FIELD) {
        if (depth == MAX_DEPTH) error(site, "receiver path too deep");
        path[depth++] = base->name;
        base = base->a;
    }
    bool unpacked = false;
    ListPlace place = row_place(s, base, address->a, &unpacked);
    check_arguments(s, place.root, address, call, origins);
    if (result.type == NEVER) return;
    Record *r = address->contract;
    int column = row_column(address);
    if (column >= 0 && !unpacked && (!depth || lookup_field(r, path[--depth]) != column))
        error(site, "invalid projected row receiver");
    unsigned flags = (unsigned)address->imm;
    Ref current = reference(address->dst, row_operand(address) | (place.target.type & TAINT));
    Ref target = current;
    Ref parents[MAX_DEPTH + 1];
    int count = 0;
    if (column >= 0 && r->constrained) {
        flags %= ROW_COLUMN;
        current = row_get(s, site, place.target, address->b, flags, false);
        parents[count++] = current;
        target = field_ref(current, r->fields[column]);
    }
    int start = target.slot;
    while (depth) {
        Record *parent = record(target.type);
        if (!parent) error(site, "invalid stored row receiver");
        if (parent->constrained) parents[count++] = target;
        target = field_value(s, target, path[--depth]);
    }
    if (actual.type != target.type || actual.slot - address->dst != target.slot - start)
        error(site, "invalid stored row receiver");
    Variable row = {.ref = current, .name = site};
    commit_receiver(s, site, &row, target, result);
    while (count) check_object(s, site, parents[--count], NULL);
    unsigned outcomes = base->kind == INDEX ? ERROR | PANIC : ERROR;
    mutate_list(s, site, &place, SET, current.slot, address->b, flags, outcomes);
}

void update_receiver(Check *s, Node *n, Ref actual, Instruction *address, Instruction *call,
                     uint16_t *origins) {
    Token *site = n->name ? n->name : n->token;
    if (!actual.type || n->kind != METHOD || (call->dispatch && call->dispatch->base))
        error(site, "a mutating method requires a writable receiver");
    if (s->contract) error(site, "contract requires a pure method");
    Instance *callee = call->callee;
    int offset = callee->result == VOID || callee->result == NEVER ? 0 : value_slots(callee->result);
    Ref result = reference(call->dst + offset, callee->result == NEVER ? NEVER : callee->args[0]);
    Node *base = n->a;
    if (address && address->op == ROW_GET) {
        update_row(s, n, actual, result, address, call, origins);
    } else {
        if (!stored_type(s, base)) error(site, "a mutating method requires a named receiver");
        Variable *root;
        Ref target = assignment_base(s, base, &root);
        if (actual.type != target.type || actual.slot != target.slot)
            error(site, "a mutating method requires a stored receiver");
        check_arguments(s, root, address, call, origins);
        if (result.type == NEVER) return;
        commit_receiver(s, site, root, target, result);
        if (s->program->has_invariants && base->kind == FIELD) check_mutation(s, site, root, base);
    }
    for (int j = value_slots(callee->args[0]) + 1; origins && j <= callee->arguments;) {
        int slot = origins[j++];
        if (!slot) continue;
        Variable *arg = argument_owner(s, slot);
        if (!arg) continue;
        int first = arg->ref.slot, past = first + value_slots(arg->ref.type);
        while (j <= callee->arguments && origins[j] >= first && origins[j] < past) ++j;
        Variable *owner = owner_of(arg);
        emit(s, arg->name, READ_BINDING, 0, owner->collection ? owner->collection : owner->ref.slot, 0, 0);
    }
}
