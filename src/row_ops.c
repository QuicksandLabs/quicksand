#include "check.h"

Ref row_get(Check *s, Token *site, Ref list, int index, unsigned flags, bool checked) {
    Record *r = row_record(list.type);
    if (!r) fatal("expected a record collection");
    require_row(site, r);
    unsigned column = flags / ROW_COLUMN;
    Type type = column ? r->fields[column - 1].type | (list.type & TAINT) : element(list.type);
    int dst = slots(s, site, value_slots(type));
    Instruction *op = row_instruction(s, site, r, ROW_GET, dst, list.slot, index, flags);
    if (checked) fallible(s, op, PANIC);
    Ref result = reference(dst, type);
    if (column) result.shape = r->fields[column - 1].shape;
    if (type_contains_text_views(result.type)) inherit_text_view_origins(&result, list);
    return result;
}

Instruction *row_update(Check *s, Token *site, Ref list, Opcode kind, int a, int b, unsigned flags) {
    Record *r = row_record(list.type);
    require_row(site, r);
    int dst = list.slot;
    Opcode code;
    switch (kind) {
    case APPEND: code = ROW_APPEND; break;
    case EXTEND: code = ROW_EXTEND; break;
    case NEW_LIST: code = ROW_CLEAR; break;
    case REVERSE: code = ROW_REVERSE; break;
    case SORT:
        a = row_order(s, site, list.type, dst);
        code = ROW_SORT;
        break;
    case INSERT: return row_instruction(s, site, r, ROW_INSERT, dst, b, a, flags);
    case SET: code = ROW_SET; break;
    case REMOVE: case POP:
        return row_instruction(s, site, r, ROW_REMOVE, a, dst, b, flags | (kind == POP ? ROW_LAST : 0));
    default: fatal("invalid row update");
    }
    return row_instruction(s, site, r, code, dst, a, b, flags);
}

static Type collection_of(Check *s, Node *n, Variable **iteration) {
    if (n->kind == INDEX) return stored_type(s, n->a);
    if (n->kind != IDENT) return UNKNOWN;
    Variable *v = lookup(s, n->token, false);
    if (!v || !v->collection) return UNKNOWN;
    *iteration = v;
    return v->collection_type;
}

Ref read_row_member(Check *s, Node *n) {
    Node *source = n->a;
    Variable *v = NULL;
    Type type = collection_of(s, source, &v);
    Record *r = row_record(type);
    if (!r || (v && v->column)) return (Ref){0};
    int column = lookup_field(r, n->name);
    if (column < 0) return (Ref){0};
    field_value(s, reference(0, element(type)), n->name);
    unsigned flags = (unsigned)(column + 1) * ROW_COLUMN;
    if (v) {
        lookup(s, source->token, true);
        return row_get(s, n->name, reference(v->collection, type), v->index, flags, false);
    }
    Ref list = value(s, source->a, type);
    bool relative;
    Ref index = index_value(s, source->b, &relative);
    return row_get(s, source->token, list, index.slot, flags | (relative ? RELATIVE : 0), true);
}

static Ref replace_member(Check *s, Node *n, Ref input, Token **path, int depth) {
    Ref base = input;
    while (depth) base = field_value(s, base, path[--depth]);
    Variable object = {.ref = input, .name = n->token};
    if (!write_member(s, n, &object, base)) {
        Ref dest = field_value(s, base, n->a->name);
        Ref value = assign_operand(s, n, dest);
        store_field(s, n->token, &object, base, dest, value);
    }
    if (s->program->has_invariants) check_mutation(s, n->token, &object, n->a);
    return input;
}

typedef struct RowPath {
    ListPlace owner;
    Ref current;
    Variable root;
    Node *receiver;
    Instruction *indices, *last_index;
    int index, binding;
    uint64_t position;
    unsigned flags, outcomes;
    bool iteration, known;
} RowPath;

static void locate_index(Check *s, Node *source, RowPath *target, bool iteration) {
    target->owner = list_place(s, source->a, iteration ? LIST_ITERATE : LIST_ASSIGN);
    bool relative;
    Instruction *before = s->instance->last;
    Ref index = index_value(s, source->b, &relative);
    target->indices = before ? before->next : s->instance->first;
    target->last_index = s->instance->last;
    target->index = index.slot;
    target->known = index.known;
    target->position = index.bits;
    if (relative) target->flags = RELATIVE;
    target->outcomes = ERROR | PANIC;
}

static Record *locate(Check *s, Node *source, RowPath *target, bool iteration) {
    Variable *v = NULL;
    Type type = collection_of(s, source, &v);
    Record *r = row_record(type);
    if (!r) return NULL;
    ListPlace *owner = &target->owner;
    target->outcomes = ERROR;
    target->iteration = iteration;
    if (v) {
        lookup(s, source->token, true);
        if (!iteration) writable(s, v, source->token, false);
        if (v->path) {
            *owner = *v->path;
            owner->borrowed = owner->root->borrowed;
            if (!iteration) writable(s, owner->root, source->token, false);
        } else {
            *owner = (ListPlace){.target = reference(v->collection, type), .base = v->collection,
                                 .root = v, .borrowed = v->borrowed};
        }
        target->index = v->index;
        target->binding = v->ref.slot;
        target->flags = v->column * ROW_COLUMN;
    } else locate_index(s, source, target, iteration);
    return r;
}

static Node *row_root(Node *receiver, Token **path, int *depth) {
    while (receiver->kind == FIELD) {
        if (*depth == MAX_DEPTH) error(receiver->token, "assignment path too deep");
        path[(*depth)++] = receiver->name;
        receiver = receiver->a;
    }
    return receiver;
}

typedef struct AddressUse {
    struct AddressUse *next;
    int slot;
} AddressUse;

struct RowEdit {
    RowPath target;
    Variable object;
    AddressUse *dependencies;
    uint64_t columns;
    bool projected;
    RowEdit *next;
};

int row_origin(RowEdit *edits, int slot) {
    for (RowEdit *edit = edits; edit; edit = edit->next) {
        Ref row = edit->object.ref;
        if (slot >= row.slot && slot - row.slot < value_slots(row.type)) return edit->target.owner.base;
    }
    return 0;
}

static void address_dependencies(RowEdit *edit, const RowPath *target) {
    for (Instruction *op = target->indices; op; op = op->next) {
        if (op->op == READ_BINDING || op->op == MUTATE_BINDING || op->op == MOVE_BINDING || op->op == WRITE_BINDING) {
            AddressUse *use = allocate(sizeof(*use));
            use->slot = op->op == READ_BINDING ? op->a : op->dst;
            use->next = edit->dependencies;
            edit->dependencies = use;
        }
        if (op == target->last_index) break;
    }
}

static bool same_cell(Token *site, const RowPath *a, const RowPath *b) {
    if (a->owner.base != b->owner.base) return false;
    if (a->flags >= ROW_COLUMN && b->flags >= ROW_COLUMN && a->flags != b->flags) return false;
    if (a->flags == b->flags) {
        if (a->index == b->index) return true;
        if (a->known && b->known) return a->position == b->position;
    }
    error(site, "possibly overlapping tuple assignment to collection rows");
}

static RowEdit *stage_cell(Check *s, Token *site, RowEdit **edits, RowPath target, Record *r) {
    while (*edits) {
        if (same_cell(site, &(*edits)->target, &target)) {
            address_dependencies(*edits, &target);
            return *edits;
        }
        edits = &(*edits)->next;
    }
    RowEdit *edit = *edits = allocate(sizeof(*edit));
    edit->target = target;
    address_dependencies(edit, &target);
    edit->projected = r && !r->constrained && target.flags < ROW_COLUMN && r->count <= 64;
    Ref list = target.owner.target;
    bool checked = target.outcomes & PANIC;
    Ref row;
    if (!r || edit->projected) {
        if (checked) fallible(s, emit(s, site, CHECK_INDEX, 0, list.slot, target.index, LIST | target.flags), PANIC);
        row = reference(slots(s, site, value_slots(element(list.type))), element(list.type));
    } else row = row_get(s, site, list, target.index, target.flags, checked);
    edit->object = (Variable){.ref = row, .name = site};
    return edit;
}

Ref edit_index(Check *s, Node *place, RowEdit **edits) {
    RowPath target = {0};
    locate_index(s, place, &target, false);
    ListPlace *owner = &target.owner;
    if (owner->entry || owner->row || owner->count)
        unsupported(place->token, "destructuring into nested list elements");
    owner->root->borrowed = owner->borrowed;
    return stage_cell(s, place->token, edits, target, NULL)->object.ref;
}

Ref edit_row(Check *s, Node *place, RowEdit **edits, Variable **root) {
    Token *path[MAX_DEPTH];
    int depth = 0;
    Node *source = row_root(place->a, path, &depth);
    RowPath target = {0};
    Record *r = locate(s, source, &target, false);
    if (!r) return (Ref){0};
    target.owner.root->borrowed = target.owner.borrowed;
    RowEdit *edit = stage_cell(s, source->token, edits, target, r);
    *root = &edit->object;
    Ref current = edit->object.ref;
    if (edit->projected) {
        Token *name = depth ? path[depth - 1] : place->name;
        int column = lookup_field(r, name);
        if (column < 0) error(name, "no stored field '%s' on %s", name->text, record_name(r));
        uint64_t bit = UINT64_C(1) << column;
        if (depth && !(edit->columns & bit)) {
            unsigned flags = target.flags | (unsigned)(column + 1) * ROW_COLUMN;
            Ref part = row_get(s, source->token, target.owner.target, target.index, flags, false);
            Ref dest = field_ref(current, r->fields[column]);
            emit(s, name, COPY, dest.slot, part.slot, 0, dest.type);
        }
        edit->columns |= bit;
    }
    while (depth) current = field_value(s, current, path[--depth]);
    return current;
}

static bool contains_slot(TupleRange dest, int slot) {
    return slot >= dest.first && slot < dest.past;
}

static bool depends_on(const RowEdit *edit, TupleRange dest) {
    if (contains_slot(dest, edit->target.index)) return true;
    for (AddressUse *use = edit->dependencies; use; use = use->next)
        if (contains_slot(dest, use->slot)) return true;
    return false;
}

void commit_rows(Check *s, Token *site, RowEdit *edits, const TupleRange *targets, int count) {
    for (RowEdit *edit = edits; edit; edit = edit->next) {
        RowPath *target = &edit->target;
        for (int j = 0; j < count; ++j) {
            if (contains_slot(targets[j], target->owner.base) || contains_slot(targets[j], target->binding) ||
                depends_on(edit, targets[j]))
                error(site, "overlapping tuple assignment");
        }
        for (RowEdit *other = edits; other; other = other->next) {
            if (edit == other) continue;
            int slot = other->target.owner.base;
            if (depends_on(edit, (TupleRange){slot, slot + 1}))
                error(site, "overlapping tuple assignment");
        }
    }
    for (RowEdit *edit = edits; edit; edit = edit->next) {
        RowPath *target = &edit->target;
        ListPlace place = target->owner;
        place.object = NULL;
        Ref row = edit->object.ref;
        if (!edit->projected)
            mutate_list(s, site, &place, SET, row.slot, target->index, target->flags, target->outcomes);
        for (uint64_t columns = edit->columns; columns; columns &= columns - 1) {
            int j = __builtin_ctzll(columns);
            Ref field = field_ref(row, record(row.type)->fields[j]);
            unsigned flags = target->flags | (unsigned)(j + 1) * ROW_COLUMN;
            mutate_list(s, site, &place, SET, field.slot, target->index, flags, target->outcomes);
        }
    }
    if (!s->program->has_invariants) return;
    for (RowEdit *edit = edits; edit; edit = edit->next) {
        ListPlace *place = &edit->target.owner;
        if (place->object) check_mutation(s, site, place->object, place->receiver);
    }
}

bool assign_row_member(Check *s, Node *n) {
    Token *path[MAX_DEPTH];
    int depth = 0;
    Node *source = row_root(n->a->a, path, &depth);
    RowPath target = {0};
    Record *r = locate(s, source, &target, false);
    if (!r) return false;
    Ref list = target.owner.target;
    unsigned flags = target.flags;
    bool checked = target.outcomes & PANIC;
    int column = depth || r->constrained || flags >= ROW_COLUMN ? -1 : lookup_field(r, n->a->name);
    Ref item;
    if (column >= 0) {
        Ref old = field_value(s, reference(0, element(list.type)), n->a->name);
        flags |= (unsigned)(column + 1) * ROW_COLUMN;
        if (n->kind == UPDATE) old = row_get(s, source->token, list, target.index, flags, checked);
        else if (checked) fallible(s, emit(s, source->token, CHECK_INDEX, 0, list.slot, target.index,
                                          LIST | (flags & RELATIVE)), PANIC);
        item = assign_operand(s, n, old);
    } else {
        Ref current = row_get(s, source->token, list, target.index, flags, checked);
        item = replace_member(s, n, current, path, depth);
    }
    mutate_list(s, source->token, &target.owner, SET, item.slot, target.index, flags, target.outcomes);
    return true;
}

bool row_list_member(Check *s, Node *receiver) {
    Node *source = receiver;
    while (source->kind == FIELD) source = source->a;
    Variable *v = NULL;
    if (source == receiver && source->kind != IDENT) return false;
    Type type = collection_of(s, source, &v);
    return row_record(type) && (source != receiver || (v && v->column)) && (stored_type(s, receiver) & LIST);
}

void row_list_place(Check *s, Node *receiver, ListPlace *place, ListUse use) {
    Token *path[MAX_DEPTH];
    int depth = 0;
    Node *source = row_root(receiver, path, &depth);
    RowPath *target = place->row = allocate(sizeof(*target));
    target->receiver = receiver;
    Record *r = locate(s, source, target, use == LIST_ITERATE);
    Ref list = target->owner.target;
    if (!r) fatal("expected a row receiver");
    if (depth == 1 && !r->constrained && target->flags < ROW_COLUMN) {
        field_value(s, reference(0, element(list.type)), path[0]);
        target->flags |= (unsigned)(lookup_field(r, path[0]) + 1) * ROW_COLUMN;
        --depth;
    }
    Ref current = row_get(s, source->token, list, target->index, target->flags, target->outcomes & PANIC);
    if (current.shape && use != LIST_ITERATE) current = fixed_copy(s, source->token, current, current.shape);
    target->current = current;
    while (depth) current = field_value(s, current, path[--depth]);
    target->root = (Variable){.name = source->token, .ref = current, .immutable = target->owner.root->immutable};
    place->root = &target->root;
    place->target = current;
}

bool borrowed_row(ListPlace *path, int base, ListPlace *write) {
    return path->row && path->row->owner.base == base && &path->row->owner != write;
}

void leave_row_list(ListPlace *place) {
    RowPath *target = place->row;
    if (place->root == &target->root) target->owner.root->borrowed = target->owner.borrowed;
}

void store_row_list(Check *s, Token *site, ListPlace *place) {
    RowPath *target = place->row;
    if (s->program->has_invariants && record(target->current.type)) {
        Variable object = {.ref = target->current, .name = site};
        check_mutation(s, site, &object, target->receiver);
    }
    if (target->iteration) writable(s, target->owner.root, site, false);
    bool borrowed = target->owner.borrowed;
    if (target->iteration) target->owner.borrowed = true;
    mutate_list(s, site, &target->owner, SET, target->current.slot, target->index, target->flags, target->outcomes);
    target->owner.borrowed = borrowed;
}

static int length_slot(Check *s, Token *site, Ref list) {
    int length = slots(s, site, 1);
    emit(s, site, LENGTH, length, list.slot, 0, 0);
    return length;
}

static void increment(Check *s, Token *site, int slot) {
    int one = constant(s, site, I64, 1).slot;
    emit(s, site, MATH, slot, slot, one, I64 | (ADD << 8));
}

static Ref element_at(Check *s, Token *site, Ref list, int index) {
    if (row_record(list.type)) return row_get(s, site, list, index, 0, false);
    int dst = slots(s, site, 1);
    emit(s, site, GET, dst, list.slot, index, list_info(list.type));
    return reference(dst, element(list.type));
}

static void next_row(Check *s, Token *site, int index, int length, Label *loop) {
    increment(s, site, index);
    emit(s, site, IF_COMPARE, 0, index, length, I64 | (LT << 8))->target = loop;
}

Ref row_search(Check *s, Token *site, Ref list, Ref needle, Opcode op) {
    Label *done = label(), *loop = label(), *end = label(), *next = label();
    bool negate = op == COMPARE && is(site, "not");
    Type type = (op == COMPARE ? BOOL : I32) | ((list.type | needle.type) & TAINT);
    int length = length_slot(s, site, list);
    int index = constant(s, site, I64, 0).slot;
    int result = op == FIND ? index : constant(s, site, type, negate).slot;
    jump(s, site, IF_FALSE, length, end);
    bind_label(s, loop);
    Ref current = element_at(s, site, list, index);
    Ref same = compare(s, site, EQ, current, needle);
    type |= same.type & TAINT;
    jump(s, site, IF_FALSE, same.slot, next);
    if (op == COUNT) increment(s, site, result);
    else {
        if (op == COMPARE) emit(s, site, CONSTANT, result, 0, 0, !negate);
        jump(s, site, JUMP, 0, done);
    }
    bind_label(s, next);
    next_row(s, site, index, length, loop);
    bind_label(s, end);
    if (op == FIND) fallible(s, emit(s, site, FAIL, 0, 0, 0, NONE), NONE);
    bind_label(s, done);
    return reference(result, type);
}

Ref row_equality(Check *s, Token *site, Ref left, Ref right, bool equal) {
    Label *done = label(), *loop = label(), *same = label();
    int length = length_slot(s, site, left), other = length_slot(s, site, right);
    int result = constant(s, site, BOOL, !equal).slot;
    emit(s, site, IF_COMPARE, 0, length, other, I64 | (NE << 8))->target = done;
    int index = constant(s, site, I64, 0).slot;
    jump(s, site, IF_FALSE, length, same);
    bind_label(s, loop);
    Ref a = element_at(s, site, left, index);
    Ref b = element_at(s, site, right, index);
    Ref part = compare(s, site, EQ, a, b);
    jump(s, site, IF_FALSE, part.slot, done);
    next_row(s, site, index, length, loop);
    bind_label(s, same);
    emit(s, site, CONSTANT, result, 0, 0, equal);
    bind_label(s, done);
    return reference(result, BOOL | ((left.type | right.type | part.type) & TAINT));
}
