#include "links.h"

typedef struct Exclusive {
    struct Exclusive *outer;
    Variable *binding;
    int token;
} Exclusive;

typedef struct IndexUse {
    struct IndexUse *next;
    Element index;
    int slot;
} IndexUse;

typedef struct Separation {
    struct Separation *outer;
    Instruction *after;
    int left, right;
    bool indices;
} Separation;

int index_identity(Check *s, Node *n) {
    if (n->kind != IDENT) return 0;
    Variable *v = lookup(s, n->token, false);
    if (!v || v->owner || v->collection || v->path || v->atomic || !integer(v->ref.type)) return 0;
    return v->ref.slot;
}

static bool since(Separation *proof, Instruction *a, Instruction *b) {
    for (Instruction *op = proof->after; op; op = op->next) {
        if (op != proof->after && op->op == LABEL) return false;
        if ((op->op == WRITE_BINDING || op->op == MUTATE_BINDING || op->op == MOVE_BINDING) &&
            (op->dst == proof->left || op->dst == proof->right)) return false;
        if (op == a) a = NULL;
        if (op == b) b = NULL;
    }
    return !a && !b;
}

static bool pair(Separation *proof, int a, int b) {
    return (proof->left == a && proof->right == b) || (proof->left == b && proof->right == a);
}

bool separate_indices(Check *s, const Element *a, const Element *b) {
    if (a->relative != b->relative) return false;
    if (a->known && b->known) return a->index != b->index;
    if (!a->identity || !b->identity || a->identity == b->identity) return false;
    for (Separation *proof = s->separate; proof; proof = proof->outer)
        if (proof->indices && pair(proof, a->identity, b->identity) && since(proof, a->start, b->start))
            return true;
    return false;
}

bool separate_pointers(Check *s, Ref a, Ref b) {
    for (Separation *proof = s->separate; proof; proof = proof->outer) {
        if (proof->indices) continue;
        Pointer *x = pointer_fact(s, proof->left);
        Pointer *y = pointer_fact(s, proof->right);
        bool copied = x && y && ((x == a.pointer && y == b.pointer) || (y == a.pointer && x == b.pointer));
        if ((copied || pair(proof, a.slot, b.slot)) && since(proof, NULL, NULL)) return true;
    }
    return false;
}

static void distinguish(Check *s, int a, int b, bool indices) {
    if (!a || !b || a == b || !s->instance->last) return;
    Separation *proof = allocate(sizeof(*proof));
    *proof = (Separation){s->separate, s->instance->last, a, b, indices};
    s->separate = proof;
}

bool checked_branch(Check *s, Node *condition, Node *body, bool yes) {
    LinkGuard *prior = s->link_guards;
    link_refinement(s, condition, yes);
    Separation *outer = s->separate;
    if (s->instance->function->addresses && condition && condition->kind == CHAIN && !condition->b->next &&
        condition->b->mode == (yes ? NE : EQ))
        distinguish(s, index_identity(s, condition->a), index_identity(s, condition->b->a), true);
    bool exits = statement(s, body);
    s->separate = outer;
    s->link_guards = prior;
    return exits;
}

Ref disjoint_pointers(Check *s, Node *call) {
    Token *t = call->token;
    Node *args = call->b;
    if (!args || !args->next || args->next->next || args->name || args->next->name)
        error(t, "disjoint expects two pointers");
    Ref a = value(s, args->a, UNKNOWN), b = value(s, args->next->a, UNKNOWN);
    if (!pointer_type(a.type) || !pointer_type(b.type)) error(t, "disjoint expects two pointers");
    if (linked_pointer(a.type) || linked_pointer(b.type)) unsupported(t, "disjoint on linked graphs");
    check_pointer(s, t, a);
    check_pointer(s, t, b);
    if (!pointer_overlap(s, a, b)) return constant(s, t, BOOL, 1);
    unsigned left = (unsigned)value_slots(pointee(a.type)), right = (unsigned)value_slots(pointee(b.type));
    unsigned flags = (UINT32_C(1) << 31) | (left << 15) | right;
    if (a.type & INDEX_POINTER) flags |= 1u << 30;
    int dst = slots(s, t, 1);
    Instruction *compare = emit(s, t, POINTER_EQUAL, dst, a.slot, b.slot, flags);
    if (a.type & INDEX_POINTER)
        compare->divisor = (uint64_t)pointer_target_bytes(pointee(a.type)) << 32 |
                           pointer_target_bytes(pointee(b.type));
    return reference(dst, BOOL);
}

void checked_separation(Check *s, Node *test) {
    if (test->kind != CALL || test->a->kind != IDENT || !is(test->a->token, "disjoint")) return;
    Node *a = test->b->a, *b = test->b->next->a;
    if (a->kind == IDENT && b->kind == IDENT) {
        Variable *x = lookup(s, a->token, false), *y = lookup(s, b->token, false);
        if (x && y && pointer_type(x->ref.type) && pointer_type(y->ref.type))
            distinguish(s, x->ref.slot, y->ref.slot, false);
        return;
    }
    if (a->kind != ADDRESS_OF || b->kind != ADDRESS_OF) return;
    a = a->a;
    b = b->a;
    if (a->kind != INDEX || b->kind != INDEX || a->a->kind != IDENT || b->a->kind != IDENT ||
        !is(a->a->token, b->a->token->text)) return;
    distinguish(s, index_identity(s, a->b), index_identity(s, b->b), true);
}

void pointer_binding(Check *s, Token *site, Variable *var, Ref source) {
    if (linked_pointer(source.type)) {
        bind_link(s, site, var, source);
        return;
    }
    if (source.type & OPTIONAL_POINTER) unsupported(site, "a nullable pointer to a non-linked value");
    if (var->owner) return;
    if (!var->ref.pointer) var->ref.pointer = source.pointer;
    Ref target = var->ref;
    if (!pointer_type(target.type) || !target.pointer || !source.pointer)
        error(site, "cannot determine the lifetime of this pointer binding");
    if (target.pointer != source.pointer || ((target.type ^ source.type) & INDEX_POINTER))
        error(site, "cannot change the borrowed group of a pointer binding");
    if (!(target.type & RESTRICT_POINTER) || var->parameter) return;
    for (Exclusive *item = s->exclusive; item; item = item->outer)
        if (item->binding == var) return;
    Exclusive *loan = allocate(sizeof(*loan));
    *loan = (Exclusive){s->exclusive, var, slots(s, site, 1)};
    s->exclusive = loan;
    emit(s, site, WRITE_BINDING, loan->token, 0, 0, 0);
}

void pointer_use(Check *s, Token *site, Ref value) {
    while (s->exclusive && s->exclusive->binding->expired) s->exclusive = s->exclusive->outer;
    for (Exclusive *loan = s->exclusive; loan; loan = loan->outer) {
        Ref target = loan->binding->ref;
        if (target.slot == value.slot) emit(s, site, READ_BINDING, 0, loan->token, 0, RESTRICT_USE);
        else if (pointer_overlap(s, target, value)) emit(s, site, MOVE_BINDING, loan->token, 0, 0, 0);
    }
}

void observe_index(Check *s, Node *n, Ref index, bool relative) {
    IndexUse *use = allocate(sizeof(*use));
    use->next = s->indices;
    use->slot = index.slot;
    use->index = (Element){.known = index.known, .index = index.bits, .relative = relative,
                           .identity = index_identity(s, n), .start = s->instance->last};
    s->indices = use;
}

static bool overlaps_column(Pointer *p, int width, Instruction *op) {
    int start, count;
    if (op->op == POINTER_VIEW) {
        count = (int)projected_width(op->imm);
        if (!count) return true;
        start = (int)(op->imm & 65535);
    } else {
        if (!row_operation(op) || row_column(op) < 0) return true;
        Field f = op->contract->fields[row_column(op)];
        start = f.offset;
        count = value_slots(f.type);
    }
    return start < p->high + width && p->low < start + count;
}

static bool storage_access(Instruction *op, int first, int past) {
    if ((op->dst >= first && op->dst < past) || (op->a >= first && op->a < past) ||
        (op->b >= first && op->b < past) || (op->c >= first && op->c < past)) return true;
    if (op->op == COPY && op->dst > 0 && op->dst < first && first < op->dst + value_slots(op->imm)) return true;
    if (!op->a || op->a >= first) return false;
    int count;
    switch (op->op) {
    case FINISH: case POINTER_ADDRESS: case COPY: case BORROW_VIEW: count = value_slots(op->imm); break;
    case STACK_ARGS: count = stack_slots(op); break;
    case ROW_APPEND: case ROW_SET: case ROW_INSERT: count = row_slots(op, 1); break;
    default: return false;
    }
    return first < op->a + count;
}

static bool element_access(Check *s, Instruction *op, Pointer *p, int width) {
    Element *element = p->element;
    int list = element->list;
    if (op->op == LENGTH || op->op == CHECK_INDEX || op->op == PREFETCH) return false;
    if (((op->op == GET || op->op == ROW_GET || op->op == POINTER_VIEW) && op->a == list) ||
        ((op->op == SET || op->op == ROW_SET) && op->dst == list)) {
        if (!overlaps_column(p, width, op)) return false;
        for (IndexUse *use = s->indices; use; use = use->next)
            if (use->slot == op->b) return !separate_indices(s, element, &use->index);
    }
    return storage_access(op, list, list + 1);
}

void observe_access(Check *s, Instruction *op) {
    if (op->op == IF_TAG || op->op == IF_REASON || op->op == LABEL) return;
    while (s->exclusive && s->exclusive->binding->expired) s->exclusive = s->exclusive->outer;
    for (Exclusive *loan = s->exclusive; loan; loan = loan->outer) {
        Ref address = loan->binding->ref;
        int width = value_slots(pointee(address.type));
        for (Pointer *p = address.pointer; p; p = p->next) {
            if (p->parameter) continue;
            int base = p->root->ref.slot;
            if (p->element ? element_access(s, op, p, width) :
                storage_access(op, base + p->low, base + p->high + width)) {
                emit(s, op->token, MOVE_BINDING, loan->token, 0, 0, 0);
                break;
            }
        }
    }
}
