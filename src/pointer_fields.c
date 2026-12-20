#include "pointers.h"
#include <string.h>

void layout_borrows(Record *r) {
    if (r->destroyers || r->constructor || r->view_of || r->dynamic || r->constrained || r->invariants ||
        r->worker || r->task || r->capability || r->base || r->has_subclass)
        unsupported(r->name, "borrowed pointer fields in a constrained or opaque record");
    r->borrows = allocate(sizeof(*r->borrows) * r->borrow_count);
    BorrowField *out = r->borrows;
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        Record *nested = borrowed_record(field.type);
        if (!nested && !pointer_type(field.type)) continue;
        const char *name = field.name ? field.name->text : format("%d", j);
        if (nested) {
            for (unsigned k = 0; k < nested->borrow_count; ++k) {
                BorrowField item = nested->borrows[k];
                *out++ = (BorrowField){item.type, field.offset + item.offset, format("%s.%s", name, item.path)};
            }
        } else {
            if (field.type & INDEX_POINTER) unsupported(r->name, "a borrowed collection element field");
            *out++ = (BorrowField){field.type, field.offset, name};
        }
    }
}

Pointer *pointer_fact(Check *s, int slot) {
    PointerSummary *info = s->instance->pointers;
    return info && (unsigned)slot < info->capacity ? info->slots[slot] : NULL;
}

static bool same_groups(Pointer *a, Pointer *b) {
    if (a == b) return true;
    while (a && b) {
        if (a->root != b->root || a->element != b->element || a->payload != b->payload ||
            a->low != b->low || a->high != b->high) return false;
        a = a->next;
        b = b->next;
    }
    return !a && !b;
}

static bool projected(Pointer *p) {
    return p->element || (p->parameter && (p->root->ref.type & INDEX_POINTER));
}

Ref pointer_value(Check *s, Ref value) {
    if (!value.pointer) value.pointer = pointer_fact(s, value.slot);
    if (value.pointer && projected(value.pointer)) value.type |= INDEX_POINTER;
    return value;
}

static Pointer **slot_entry(Check *s, int slot) {
    PointerSummary *info = pointer_info(s);
    if ((unsigned)slot >= info->capacity) {
        unsigned capacity = info->capacity ? info->capacity : 16;
        while (capacity <= (unsigned)slot) capacity *= 2;
        Pointer **map = allocate(sizeof(*map) * capacity);
        if (info->capacity) memcpy(map, info->slots, info->capacity * sizeof(*map));
        info->slots = map;
        info->capacity = capacity;
    }
    return info->slots + slot;
}

void remember_pointer(Check *s, Token *site, int slot, Pointer *pointer) {
    if (!pointer) error(site, "cannot determine the lifetime of this safe pointer");
    for (Pointer *p = pointer->next; p; p = p->next)
        if (projected(p) != projected(pointer))
            error(site, "cannot combine indexed and direct pointer fields");
    Pointer **entry = slot_entry(s, slot);
    if (!s->rebind_borrows && *entry && !same_groups(*entry, pointer))
        error(site, "cannot change a borrowed field's group on a conditional or repeating path");
    *entry = pointer;
}

Ref pointer_field(Check *s, Ref parent, BorrowField *field) {
    return pointer_value(s, reference(parent.slot + field->offset, field->type));
}

static void assign_pointer(Check *s, Token *site, int dst, int src) {
    Pointer *value = pointer_fact(s, src);
    Pointer *prior = pointer_fact(s, dst);
    if ((!s->rebind_borrows || s->depth) && prior && value && !same_groups(prior, value)) {
        if (s->jumps || s->loop || s->handler || s->guards)
            error(site, "cannot change a borrowed field's group on a repeating or exceptional path");
        Pointer *joined = NULL;
        for (Pointer *p = prior; p; p = p->next) include_pointer(&joined, *p);
        for (Pointer *p = value; p; p = p->next) include_pointer(&joined, *p);
        *slot_entry(s, dst) = joined;
        value = joined;
    }
    remember_pointer(s, site, dst, value);
}

void copy_pointers(Check *s, Token *site, int dst, int src, Type type) {
    if (pointer_type(type)) {
        if (linked_pointer(type)) return;
        assign_pointer(s, site, dst, src);
        return;
    }
    Record *r = borrowed_record(type);
    if (!r) return;
    for (unsigned j = 0; j < r->borrow_count; ++j) {
        unsigned offset = r->borrows[j].offset;
        assign_pointer(s, site, dst + offset, src + offset);
    }
}

void join_borrowed(Check *s, Token *site, Ref result, Ref arm) {
    Record *r = record(result.type);
    for (unsigned j = 0; j < r->borrow_count; ++j) {
        Ref source = pointer_field(s, arm, r->borrows + j);
        Ref target = pointer_field(s, result, r->borrows + j);
        join_pointer(site, &target, source);
        *slot_entry(s, target.slot) = target.pointer;
    }
}

void check_borrowed(Check *s, Token *site, Ref value) {
    Record *r = record(value.type);
    for (unsigned j = 0; j < r->borrow_count; ++j) {
        BorrowField *field = r->borrows + j;
        Ref item = pointer_field(s, value, field);
        check_pointer(s, site, item);
        if (!(field->type & RESTRICT_POINTER)) continue;
        for (unsigned k = 0; k < r->borrow_count; ++k) {
            BorrowField *peer = r->borrows + k;
            if (k == j || (k < j && (peer->type & RESTRICT_POINTER))) continue;
            Ref other = pointer_field(s, value, peer);
            if (pointer_overlap(s, item, other))
                error(site, "cannot prove fields '%s' and '%s' disjoint in %s, use distinct fields or copy",
                      field->path, peer->path, record_name(r));
        }
    }
}

void returned_fields(Check *s, Token *site, Ref result, Pointer *sources) {
    Record *r = record(result.type);
    for (Pointer *source = sources; source; source = source->next) {
        if (!source->output || source->output > (unsigned)r->slots)
            error(site, "cannot determine the returned pointer field's lifetime");
        Pointer origin = *source;
        origin.output = 0;
        include_pointer(slot_entry(s, result.slot + source->output - 1), origin);
    }
}

void borrow_parameter(Check *s, Variable *var, unsigned index) {
    Record *r = record(var->ref.type);
    for (unsigned j = 0; j < r->borrow_count; ++j) {
        BorrowField *field = r->borrows + j;
        Variable *leaf = allocate(sizeof(*leaf));
        leaf->name = var->name;
        leaf->ref = reference(var->ref.slot + field->offset, field->type);
        if (projected_field(s->instance->borrow_layout, leaf->ref.slot)) leaf->ref.type |= INDEX_POINTER;
        leaf->parameter = true;
        leaf->owner = var;
        pointer_parameter(s, leaf, index);
        leaf->ref.pointer->field = field->offset + 1;
    }
}

const BorrowLayout *borrow_layout(Check *s, Function *f, Ref *args, unsigned total) {
    BorrowLayout *layout = NULL;
    unsigned base = 1;
    for (int j = 0; j < f->count; ++j) {
        Ref arg = args[j];
        Record *r = borrowed_record(arg.type);
        for (unsigned k = 0; r && k < r->borrow_count; ++k) {
            BorrowField *field = r->borrows + k;
            Ref item = pointer_field(s, arg, field);
            if (!(item.type & INDEX_POINTER)) continue;
            if (!layout) {
                unsigned bytes = total / 8 + 1;
                layout = allocate(sizeof(*layout) + bytes);
                layout->size = bytes;
            }
            unsigned slot = base + field->offset;
            layout->bits[slot / 8] |= 1u << (slot % 8);
        }
        base += value_slots(arg.type);
    }
    return layout;
}

void record_writes(Check *s, Pointer *p) {
    PointerSummary *info = pointer_info(s);
    info->writes |= UINT64_C(1) << (p->parameter - 1);
    if (p->field) {
        if (!info->write_slots) info->write_slots = allocate((size_t)s->instance->arguments + 1);
        info->write_slots[p->root->ref.slot] = 1;
    }
}
