#include "links.h"
#include "unit.h"

typedef struct {
    Ref address;
    Ref target;
} Indirect;

PointerSummary *pointer_info(Check *s) {
    Instance *i = s->instance;
    if (!i->pointers) i->pointers = allocate(sizeof(PointerSummary));
    return i->pointers;
}

static bool plain_group(Record *r) {
    return r && !r->quantity && !r->view_of && !r->tag_type && !r->worker && !r->capability &&
           !r->destroyers && !r->constrained && !r->invariants && !r->task &&
           !vector_type(r->type);
}

bool plain_target(Type type) {
    if (integer(type) || floating(type) || unqualified(type) == BOOL) return true;
    Record *r = record(type);
    if (!plain_group(r) || !r->count) return false;
    value_slots(type);
    for (int j = 0; j < r->count; ++j)
        if (!plain_target(r->fields[j].type)) return false;
    return true;
}

/* Native target layout is independent of flattened compiler slots. */
unsigned pointer_target_bytes(Type type) {
    if (!plain_target(type)) return 0;
    Record *r = record(type);
    if (r) return r->bytes <= MAX_HEAP ? (unsigned)r->bytes : 0;
    return element_bytes(type);
}

static bool pointer_projection(Type base, unsigned flat, Type target, unsigned *offset) {
    if (!flat && base == target) return true;
    Record *r = record(base);
    if (!plain_group(r)) return false;
    value_slots(base);
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        unsigned first = (unsigned)f.offset;
        if (flat < first || flat - first >= (unsigned)value_slots(f.type)) continue;
        if (f.shape) return false;
        *offset += f.byte_offset;
        return pointer_projection(f.type, flat - first, target, offset);
    }
    return false;
}

static void pointer_cell(Instruction *op, Type base, unsigned flat) {
    Record *r = record(base);
    Type cell = r ? r->flat[flat] : base;
    Type type = unqualified(unit_storage(cell)) & ~WRAP;
    unsigned offset = 0;
    if ((type == BOOL || integer(type) || floating(type)) &&
        pointer_projection(base, flat, cell, &offset)) {
        op->cell_type = (uint8_t)type;
        op->scratch = offset;
    }
}

static bool readable_union(Type type) {
    Record *r = record(type);
    if (!r || !r->tag_type || r->constrained || r->invariants) return false;
    value_slots(type);
    for (int j = 1; j < r->slots; ++j)
        if (r->flat[j] == UNION_SLOT) return false;
    return true;
}

bool payload_target(Type type) {
    Record *r = record(type);
    return (r && r->tag_type) || plain_target(type) || (list_depth(type) == 1 && !view_list(type));
}

int open_payload(Check *s, Node *subject, Ref source, Variable **owner) {
    Record *r = record(source.type);
    if (!r || !r->tag_type || r->constrained || r->invariants) return 0;
    Node *base = subject;
    while (base->kind == FIELD) base = base->a;
    if (base->kind != IDENT) return 0;
    Variable *root = lookup(s, base->token, false);
    if (!root || root->pattern_copy || (root->owner && !root->payload) ||
        root->collection || root->path || root->pin || root->output ||
        root == s->receiver || source.slot < root->ref.slot ||
        source.slot + r->slots > root->ref.slot + value_slots(root->ref.type)) return 0;
    if (source.type != root->ref.type && !plain_group(record(root->ref.type))) return 0;
    if (root->payload && source.merged) {
        *owner = root->owner;
        return root->payload;
    }
    int marker = slots(s, subject->token, 1);
    pointer_info(s)->child_groups = true;
    emit(s, subject->token, WRITE_BINDING, marker, 0, source.slot, PAYLOAD_USE);
    *owner = root->payload ? root->owner : root;
    return marker;
}

void include_pointer(Pointer **set, Pointer value) {
    for (Pointer *p = *set; p; p = p->next) {
        if (p->root != value.root || p->element != value.element || p->payload != value.payload ||
            p->output != value.output) continue;
        if (value.low < p->low) p->low = value.low;
        if (value.high > p->high) p->high = value.high;
        return;
    }
    Pointer *item = allocate(sizeof(*item));
    *item = value;
    item->next = *set;
    *set = item;
}

static void project(Pointer **set, Pointer *source, int low, int high) {
    for (Pointer *p = source; p; p = p->next) {
        Pointer target = *p;
        target.low += low;
        target.high += high;
        include_pointer(set, target);
    }
}

void pointer_parameter(Check *s, Variable *var, unsigned index) {
    Type type = var->ref.type;
    Function *f = s->instance->function;
    if (f->parallel || f->transaction) error(var->name, "a borrowed pointer cannot escape to a worker");
    if (f->params[index].rest || f->params[index].value)
        error(var->name, "a pointer parameter requires an explicit, non-variadic argument");
    if (borrowed_record(type)) {
        borrow_parameter(s, var, index);
        return;
    }
    if (linked_pointer(type)) {
        track_link(s, var, index);
        return;
    }
    if (pool_pointer(type)) {
        pool_parameter(s, var, index);
        include_pointer(&var->ref.pointer, (Pointer){.root = var, .parameter = index + 1});
        remember_pointer(s, var->name, var->ref.slot, var->ref.pointer);
        return;
    }
    if (type & OPTIONAL_POINTER) unsupported(var->name, "a nullable pointer to a non-linked value");
    if (!plain_target(pointee(type)) && !((type & CONST_POINTER) && readable_union(pointee(type))))
        error(var->name, "expected a pointer to a scalar, plain record or read-only scalar union");
    include_pointer(&var->ref.pointer, (Pointer){.root = var, .parameter = index + 1});
    remember_pointer(s, var->name, var->ref.slot, var->ref.pointer);
}

void join_pointer(Token *site, Ref *target, Ref source) {
    if (!pointer_type(source.type) || !source.pointer)
        error(site, "cannot determine the target of this safe pointer");
    if (pointee(target->type) != pointee(source.type))
        error(site, "a pointer selection must preserve the target type");
    project(&target->pointer, source.pointer, 0, 0);
}

static void observe(Check *s, Token *site, Pointer *p) {
    for (; p; p = p->next) {
        if (p->node) {
            observe_link(s, site, p);
            continue;
        }
        Variable *root = p->field ? p->root->owner : p->root;
        emit(s, site, READ_BINDING, 0, root->ref.slot, 0, 0);
        if (p->element) emit(s, site, READ_BINDING, 0, p->element->descriptor, 0, INDEXED_USE);
        if (p->payload) emit(s, site, READ_BINDING, 0, p->payload, 0, PAYLOAD_USE);
    }
}

void keep_pointer(Check *s, Token *site, Ref address) {
    Record *r = borrowed_record(address.type);
    if (r) {
        for (unsigned j = 0; j < r->borrow_count; ++j)
            keep_pointer(s, site, pointer_field(s, address, r->borrows + j));
        return;
    }
    for (Pointer *p = address.pointer; p; p = p->next) {
        if (p->element) emit(s, site, KEEP_ALIVE, 0, p->element->list, 0, p->element->type);
        else if (p->payload) emit(s, site, KEEP_ALIVE, 0, p->root->ref.slot, 0, p->root->ref.type);
    }
}

void check_pointer(Check *s, Token *site, Ref value) {
    remember_pointer(s, site, value.slot, value.pointer);
    for (Pointer *p = value.pointer; p; p = p->next)
        if (p->root->expired) error(site, "pointer outlives borrowed value '%s'", p->root->name->text);
    observe(s, site, value.pointer);
    if (s->exclusive) pointer_use(s, site, value);
}

static void return_origin(Check *s, Token *site, Ref result, unsigned output) {
    PointerSummary *info = pointer_info(s);
    if (!result.pointer) error(site, "cannot determine the returned pointer's lifetime");
    for (Pointer *p = result.pointer; p; p = p->next) {
        if (!p->parameter)
            error(site, "cannot return a pointer into local value '%s'", p->root->name->text);
        info->returns |= UINT64_C(1) << (p->parameter - 1);
        Pointer origin = *p;
        origin.output = output;
        include_pointer(&info->sources, origin);
    }
}

void pointer_return(Check *s, Token *site, Ref result) {
    if (pool_pointer(result.type)) error(site, "a borrowed pool owner cannot be returned");
    if (linked_pointer(result.type))
        error(site, "a linked node pointer cannot escape its allocation without a lifetime proof");
    Record *r = borrowed_record(result.type);
    if (!r) {
        return_origin(s, site, result, 0);
        return;
    }
    for (unsigned j = 0; j < r->borrow_count; ++j) {
        BorrowField *field = r->borrows + j;
        return_origin(s, site, pointer_field(s, result, field), field->offset + 1);
    }
}

static bool needs_separation(Type a, Type b, bool field_a, bool field_b, bool same) {
    if ((a ^ b) & CONST_POINTER) return true;
    return ((a & RESTRICT_POINTER) && (!field_a || same)) ||
           ((b & RESTRICT_POINTER) && (!field_b || same));
}

static bool separated(Pointer *p, Pointer *q) {
    if (p->element && q->element) return p->element->list != q->element->list;
    if (p->element || q->element) return true;
    if (!p->parameter || !q->parameter)
        return p->root != q->root;
    if (p->root == q->root) return false;
    Type a = p->root->ref.type;
    Type b = q->root->ref.type;
    return needs_separation(a, b, p->field, q->field, p->parameter == q->parameter);
}

bool pointer_overlap(Check *s, Ref a, Ref b) {
    if (s->separate && separate_pointers(s, a, b)) return false;
    if ((a.type ^ b.type) & INDEX_POINTER) return false;
    int left = value_slots(pointee(a.type)), right = value_slots(pointee(b.type));
    for (Pointer *p = a.pointer; p; p = p->next) {
        for (Pointer *q = b.pointer; q; q = q->next) {
            if (separated(p, q)) continue;
            if (p->element && q->element && separate_indices(s, p->element, q->element)) continue;
            if (p->root != q->root || (p->low < q->high + right && q->low < p->high + left))
                return true;
        }
    }
    return false;
}

static void mutable_target(Check *s, Token *site, Ref address, bool call) {
    if (address.type & CONST_POINTER) error(site, "cannot write through a const pointer");
    if (pure_clause(s)) error(site, "a contract cannot write through a pointer");
    for (Pointer *p = address.pointer; p; p = p->next) {
        Variable *root = p->root;
        if (p->parameter) {
            record_writes(s, p);
            if (call && s->handler) {
                for (Variable *other = s->parameters; other; other = other->next) {
                    if (pointer_type(other->ref.type) && other->ref.pointer &&
                        !separated(p, other->ref.pointer))
                        capture_receiver(s, other);
                    Record *r = borrowed_record(other->ref.type);
                    for (unsigned j = 0; r && j < r->borrow_count; ++j) {
                        Ref field = pointer_field(s, other->ref, r->borrows + j);
                        if (!field.pointer || !separated(p, field.pointer)) {
                            capture_receiver(s, other);
                            break;
                        }
                    }
                }
            }
        } else {
            writable(s, root, site, !p->element);
            emit(s, site, MUTATE_BINDING, root->ref.slot, 0, 0, 0);
            if (call) capture_receiver(s, root);
        }
    }
}

static bool value_overlap(Ref address, int slot, int width) {
    for (Pointer *p = address.pointer; p; p = p->next) {
        if (p->parameter) continue;
        if (p->element) {
            if (slot <= p->element->list && p->element->list < slot + width) return true;
            continue;
        }
        int start = p->root->ref.slot;
        if (slot < start + p->high + value_slots(pointee(address.type)) && start + p->low < slot + width)
            return true;
    }
    return false;
}

typedef struct {
    Ref value;
    int parameter;
    BorrowField *field;
    unsigned slot;
} PointerArgument;

static const char *argument_name(Function *f, PointerArgument arg) {
    const char *name = f->params[arg.parameter].name->text;
    return arg.field ? format("%s.%s", name, arg.field->path) : name;
}

static unsigned pointer_arguments(Check *s, Instance *target, Ref *arguments, PointerArgument **items) {
    Function *f = target->function;
    unsigned count = 0;
    for (int j = 0; j < f->count; ++j) {
        Record *r = borrowed_record(arguments[j].type);
        count += r ? r->borrow_count : pointer_type(arguments[j].type);
    }
    PointerArgument *list = allocate(sizeof(*list) * count);
    unsigned next = 0, slot = 1;
    for (int j = 0; j < f->count; ++j) {
        Ref arg = arguments[j];
        Record *r = borrowed_record(arg.type);
        if (pointer_type(arg.type)) list[next++] = (PointerArgument){arg, j, NULL, slot};
        for (unsigned k = 0; r && k < r->borrow_count; ++k) {
            BorrowField *field = r->borrows + k;
            Ref value = pointer_field(s, arg, field);
            list[next++] = (PointerArgument){value, j, field, slot + field->offset};
        }
        slot += value_slots(arg.type);
    }
    *items = list;
    return count;
}

Pointer *pointer_call(Check *s, Node *call, Instance *target, Ref *arguments,
                      const uint16_t *origins, bool indirect) {
    Function *f = target->function;
    PointerSummary *info = target->pointers;
    Token *site = call->token;
    if (indirect) error(site, "a borrowed pointer cannot escape to a worker, dispatch or tail call");
    PointerArgument *items;
    unsigned count = pointer_arguments(s, target, arguments, &items);
    for (unsigned j = 0; j < count; ++j) {
        PointerArgument item = items[j];
        Ref arg = item.value;
        if (item.field && !!(arg.type & INDEX_POINTER) != projected_field(target->borrow_layout, item.slot))
            error(site, "cannot determine the representation of this borrowed field");
        if (!info || !arg.pointer) error(site, "cannot determine the lifetime of '%s'", argument_name(f, item));
        check_pointer(s, site, arg);
        if (linked_pointer(arg.type)) continue;
        bool write = target->active ? !(arg.type & CONST_POINTER) :
                     item.field ? info->write_slots && info->write_slots[item.slot] :
                     (info->writes & (UINT64_C(1) << item.parameter)) != 0;
        for (int k = 0; origins && write && k < f->count; ++k) {
            if (k == item.parameter || !origins[k]) continue;
            if (value_overlap(arg, origins[k], value_slots(arguments[k].type)))
                error(site, "'%s' can write a borrowed argument '%s', use copy",
                      argument_name(f, item), f->params[k].name->text);
        }
        for (unsigned k = 0; k < j; ++k) {
            PointerArgument peer = items[k];
            if (!needs_separation(arg.type, peer.value.type, item.field, peer.field,
                                  item.parameter == peer.parameter)) continue;
            if (pointer_overlap(s, arg, peer.value))
                error(site, "cannot prove '%s' and '%s' disjoint in '%s', use distinct fields or copy",
                      argument_name(f, peer), argument_name(f, item), f->name->text);
        }
        if (write) mutable_target(s, site, arg, true);
    }
    if (info && info->links) link_call(s, site, target, arguments);
    if (!pointer_type(target->result) && !borrowed_record(target->result)) return NULL;
    if (target->active || !info || !info->sources)
        error(site, "cannot determine the returned pointer's lifetime");
    Pointer *result = NULL;
    for (Pointer *p = info->sources; p; p = p->next) {
        Ref source = arguments[p->parameter - 1];
        Pointer *actual = p->field ? pointer_fact(s, source.slot + p->field - 1) : source.pointer;
        if (!actual) error(site, "cannot determine the returned pointer's lifetime");
        for (; actual; actual = actual->next) {
            Pointer projected = *actual;
            projected.low += p->low;
            projected.high += p->high;
            projected.output = p->output;
            include_pointer(&result, projected);
        }
    }
    return result;
}

bool indirect_field(Node *n) {
    while (n->kind == FIELD) n = n->a;
    return n->kind == DEREFERENCE;
}

static Node *field_path(Node *n, Token **fields, int *count) {
    while (n->kind == FIELD) {
        if (*count == MAX_DEPTH) error(n->token, "pointer field path too deep");
        fields[(*count)++] = n->name;
        n = n->a;
    }
    return n;
}

static Indirect indirect(Check *s, Node *n) {
    int count = 0;
    Token *fields[MAX_DEPTH];
    Node *base = field_path(n, fields, &count);
    Ref address = value(s, base->a, UNKNOWN);
    if (!pointer_type(address.type)) error(base->token, "expected a safe pointer");
    Ref target = reference(0, pointee(address.type));
    while (count) target = field_value(s, target, fields[--count]);
    return (Indirect){address, target};
}

static Ref indexed_address(Check *s, Node *base, Token **fields, int count) {
    Token *path[MAX_DEPTH];
    int depth = 0;
    Token *site = base->token;
    Node *owner = field_path(base->a, path, &depth);
    if (owner->kind != IDENT) error(site, "a borrowed element requires a named list or array");
    Variable *var = lookup(s, owner->token, true);
    if (var->pattern_copy) error(site, "a borrowed payload requires a stable subject and matching field offsets");
    Variable *root = var;
    while (root->owner) root = root->owner;
    if (root->collection || root->path || root->pin || root->output ||
        (root == s->receiver && is_constructor(s->instance->function)))
        error(site, "a borrowed element requires a stable owner");
    if (s->instance->scalar_locals) check_scalar_argument(s, site, root->ref, true);
    if (!var->payload && record(root->ref.type) && !plain_group(record(root->ref.type)))
        error(site, "cannot borrow an element of a constrained group");
    Ref list = var->ref;
    while (depth) {
        if (!plain_group(record(list.type))) error(site, "expected a plain record");
        list = field_value(s, list, path[--depth]);
    }
    if (list_depth(list.type) != 1 || table_type(list.type) || view_list(list.type))
        error(site, "a borrowed element requires a flat list or array");
    Record *whole = count ? NULL : row_record(list.type);
    if (whole && var->row_layout > ROW_AOS)
        error(site, "cannot borrow a whole split row, take a pointer to a column or gather a copy");
    Ref target = reference(0, element(list.type));
    unsigned column_offset = 0;
    bool top = true;
    while (count) {
        Record *r = record(target.type);
        if (!plain_group(r)) error(site, "expected a plain row field");
        Token *field = fields[--count];
        target = field_value(s, target, field);
        if (!top) column_offset += r->fields[lookup_field(r, field)].byte_offset;
        top = false;
    }
    if (target.shape || !plain_target(target.type))
        error(site, "expected a scalar or plain record element");
    bool relative, prior = root->borrowed;
    root->borrowed = true;
    Ref index = index_value(s, base->b, &relative);
    root->borrowed = prior;
    if (!index.known) {
        int captured = slots(s, site, 1);
        emit(s, site, COPY, captured, index.slot, 0, index.type);
        index.slot = captured;
        if (s->exclusive) observe_index(s, base->b, index, relative);
    }
    int width = value_slots(target.type);
    unsigned flags = row_record(list.type) ? ((unsigned)width << 16) | target.slot : list.type;
    if (relative) flags |= UINT32_C(1) << 31;
    Type type = borrow_pointer_type(target.type, 0, true, var->immutable || root->immutable);
    Ref result = reference(slots(s, site, width + 1), type);
    pointer_info(s)->child_groups = true;
    Element *e = allocate(sizeof(*e));
    *e = (Element){.list = list.slot, .descriptor = result.slot, .type = list.type,
                   .position = index.slot, .flags = relative ? RELATIVE : 0,
                   .known = index.known, .relative = relative, .index = index.bits};
    e->identity = index_identity(s, base->b);
    e->start = s->instance->last;
    if (relative && list.shape) {
        e->relative = false;
        e->index += list.shape;
    }
    include_pointer(&result.pointer, (Pointer){.root = root, .element = e, .payload = var->payload,
                                       .low = target.slot, .high = target.slot});
    Instruction *view = emit(s, site, POINTER_VIEW, result.slot, list.slot, index.slot, flags);
    view->contract = whole;
    view->scratch = column_offset;
    view->cell_extent = pointer_target_bytes(target.type);
    fallible(s, view, PANIC);
    emit(s, site, WRITE_BINDING, result.slot, 0, 0, 0);
    return result;
}

Ref take_address(Check *s, Node *n) {
    Token *t = n->token;
    if (!s->unevaluated && (s->comptime_budget || pure_clause(s)))
        error(t, "taking a safe pointer requires an executable body");
    pointer_info(s);
    if (indirect_field(n->a)) {
        Indirect place = indirect(s, n->a);
        if (linked_pointer(place.address.type)) unsupported(t, "borrowing a linked node field");
        if (pool_pointer(place.address.type)) unsupported(t, "borrowing a pool field");
        int offset = place.target.slot;
        Ref result = reference(place.address.slot,
                               borrow_pointer_type(place.target.type, place.address.type, false, false));
        if (offset || ((place.address.type & INDEX_POINTER) && place.target.type != pointee(place.address.type))) {
            result.slot = slots(s, t, 1);
            Instruction *projection = emit(s, t, POINTER_OFFSET, result.slot, place.address.slot, 0, offset);
            if (place.address.type & INDEX_POINTER) {
                projection->cell_extent = UINT32_MAX;
                unsigned physical = 0;
                if (pointer_projection(pointee(place.address.type), (unsigned)offset, place.target.type, &physical)) {
                    projection->scratch = physical;
                    projection->cell_extent = pointer_target_bytes(place.target.type);
                }
            }
        }
        project(&result.pointer, place.address.pointer, offset, offset);
        return result;
    }
    int count = 0;
    Token *fields[MAX_DEPTH];
    Node *base = field_path(n->a, fields, &count);
    if (base->kind == INDEX) return indexed_address(s, base, fields, count);
    if (base->kind != IDENT) error(t, "a safe pointer requires a stable variable or field");
    Token *name = base->token;
    Variable *root = lookup(s, name, false);
    if ((root && root->atomic) || (!root && s->module->atomics && global_atomic(s->module, name)))
        error(t, "an atomic address requires an atomic pointer parameter");
    Variable *var = lookup(s, name, true);
    if (var->ref.merged && record(var->ref.type) && record(var->ref.type)->tag_type)
        error(t, "a merged union has no standalone address, use copy or a separate variant");
    if (var->pattern_copy) error(t, "a borrowed payload requires a stable subject and matching field offsets");
    root = var;
    while (root->owner) root = root->owner;
    if (root->collection || root->path || root->ref.shape || root->pin || root->output ||
        (root == s->receiver && is_constructor(s->instance->function)))
        error(t, "cannot take a stable address of '%s'", name->text);
    if (s->instance->scalar_locals) check_scalar_argument(s, t, root->ref, true);
    if (!var->payload && record(root->ref.type) && !plain_group(record(root->ref.type)) &&
        !readable_union(root->ref.type))
        error(t, "cannot take a pointer into a constrained or managed group");
    Ref target = var->ref;
    if (count && pool_layout(target.type)) unsupported(t, "borrowing a pool field");
    while (count) {
        if (!plain_group(record(target.type))) error(t, "pointer field requires a plain record");
        target = field_value(s, target, fields[--count]);
    }
    bool tagged = readable_union(target.type);
    if (target.shape || (!plain_target(target.type) && !tagged && !pool_layout(target.type)))
        error(t, "expected a pointer to a scalar or plain record");
    Type type = borrow_pointer_type(target.type, 0, false, var->immutable || root->immutable || tagged);
    int offset = target.slot - root->ref.slot;
    Ref result = reference(slots(s, t, 1), type);
    include_pointer(&result.pointer, (Pointer){.root = root, .low = offset, .high = offset, .payload = var->payload});
    emit(s, t, POINTER_ADDRESS, result.slot, target.slot, 0, target.type);
    return result;
}

static Element *direct_element(Check *s, Indirect place, unsigned *flags) {
    Pointer *p = place.address.pointer;
    if (s->exclusive || !p || !p->element || p->next || p->low != p->high) return NULL;
    Element *e = p->element;
    *flags = e->flags;
    Record *r = row_record(e->type);
    int slot = p->low + place.target.slot;
    if (!slot && place.target.type == element(e->type)) return e;
    if (!r) return NULL;
    for (int j = 0; j < r->count; ++j) {
        Field *field = &r->fields[j];
        if (field->offset != slot || field->type != place.target.type) continue;
        *flags |= (unsigned)(j + 1) * ROW_COLUMN;
        return e;
    }
    return NULL;
}

static Ref load_target(Check *s, Token *t, Indirect place) {
    unsigned flags;
    Element *e = direct_element(s, place, &flags);
    if (e) {
        if (row_record(e->type))
            return row_get(s, t, reference(e->list, e->type), e->position, flags, false);
        int result = slots(s, t, 1);
        emit(s, t, GET, result, e->list, e->position, e->type | flags);
        return reference(result, place.target.type);
    }
    int width = value_slots(place.target.type);
    int dst = slots(s, t, width);
    bool indexed = (place.address.type & INDEX_POINTER) != 0;
    for (int j = 0; j < width; ++j) {
        Instruction *load = emit(s, t, indexed ? POINTER_GET : POINTER_LOAD, dst + j, place.address.slot, 0, place.target.slot + j);
        if (indexed) pointer_cell(load, pointee(place.address.type), (unsigned)(place.target.slot + j));
    }
    keep_pointer(s, t, place.address);
    return reference(dst, place.target.type);
}

Ref dereference(Check *s, Node *n) {
    Indirect place = indirect(s, n);
    if (pool_pointer(place.address.type)) return pool_read(s, n, place.address);
    if (linked_pointer(place.address.type)) return link_read(s, n, place.address);
    return load_target(s, n->token, place);
}

void pointer_assign(Check *s, Node *n) {
    Indirect place = indirect(s, n->a);
    if (pool_pointer(place.address.type)) {
        pool_write(s, n, place.address);
        return;
    }
    if (linked_pointer(place.address.type)) {
        link_write(s, n, place.address);
        return;
    }
    Token *t = n->token;
    Ref old = n->kind == UPDATE ? load_target(s, t, place) : reference(0, place.target.type);
    Ref input = assign_operand(s, n, old);
    observe(s, t, place.address.pointer);
    if (s->exclusive) pointer_use(s, t, place.address);
    mutable_target(s, t, place.address, false);
    int width = value_slots(place.target.type);
    unsigned flags;
    Element *e = direct_element(s, place, &flags);
    if (e) {
        Instruction *store = row_record(e->type) ?
            row_update(s, t, reference(e->list, e->type), SET, input.slot, e->position, flags) :
            emit(s, t, SET, e->list, input.slot, e->position, e->type | flags);
        fallible(s, store, ERROR);
    } else if (place.address.type & INDEX_POINTER) {
        for (int j = 0; j < width; ++j) {
            Instruction *store = emit(s, t, POINTER_SET, place.address.slot, input.slot + j, 0, place.target.slot + j);
            pointer_cell(store, pointee(place.address.type), (unsigned)(place.target.slot + j));
            fallible(s, store, ERROR);
        }
        keep_pointer(s, t, place.address);
    } else {
        for (int j = 0; j < width; ++j)
            emit(s, t, POINTER_STORE, 0, place.address.slot, input.slot + j, place.target.slot + j);
        keep_pointer(s, t, place.address);
    }
    if (s->exclusive) pointer_use(s, t, place.address);
}
