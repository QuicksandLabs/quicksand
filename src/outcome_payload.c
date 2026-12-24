#include "compiler.h"
#include "unit.h"
#include "generic.h"
#include <stdlib.h>

static bool scalar_payload(Type type) {
    Type scalar = unit_storage(type);
    return integer(scalar) || floating(scalar) || unqualified(scalar) == BOOL;
}

static bool text_payload(Type type) {
    return string(type) && !text_view_type(type);
}

typedef struct Enclosing {
    const Record *record;
    const struct Enclosing *outer;
} Enclosing;

static bool stored_payload(Type type, const Enclosing *outer) {
    type = list_leaf(type);
    if (table_type(type) || (type & (POINTER_TYPE | TYPE_VARIABLE | SIZE_ARGUMENT)) || text_view_type(type)) return false;
    Record *r = record(type);
    if (!r || vector_type(type)) return true;
    if (r->view_of || r->interface || r->worker || r->task || r->capability || r->destroyers || r->borrow_count ||
        r->view_capture || r->callable) return false;
    for (const Enclosing *at = outer; at; at = at->outer)
        if (at->record == r) return true;
    Enclosing here = {r, outer};
    for (int j = 0; j < r->count; ++j)
        if (!stored_payload(r->fields[j].type, &here)) return false;
    return true;
}

static bool list_payload(Type type) {
    return (type & LIST) && stored_payload(type, NULL);
}

bool plain_outcome_payload(Type type) {
    if (scalar_payload(type) || text_payload(type) || list_payload(type)) return true;
    Record *r = record(type);
    if (!r || r->quantity || r->view_of || r->tag_type || r->worker || r->task || r->capability ||
        r->destroyers || r->constrained || r->invariants || vector_type(type)) return false;
    value_slots(type);
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].shape || !plain_outcome_payload(r->fields[j].type)) return false;
    return !outcome_fields(type)->beyond;
}

static void append_field(OutcomeFields *fields, OutcomeField field) {
    unsigned cell;
    if (field.kind == OUTCOME_TEXT || field.kind == OUTCOME_LIST) {
        if (outcome_owned_cell(field.offset, &cell)) fields->managed |= UINT64_C(1) << cell;
        else fields->beyond = true;
    }
    fields->items[fields->count++] = field;
}

static uint32_t place(OutcomeFields *fields, OutcomePayload part) {
    uint32_t offset;
    if (!outcome_align(fields->layout.bytes, part.alignment, &offset) || part.bytes > UINT32_MAX - offset)
        fatal("typed outcome layout overflow");
    fields->layout.bytes = offset + part.bytes;
    if (part.alignment > fields->layout.alignment) fields->layout.alignment = part.alignment;
    return offset;
}

typedef struct {
    uint32_t offset;
    int field;
} FieldPlace;

static int memory_order(const void *a, const void *b) {
    const FieldPlace *x = a, *y = b;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return x->field - y->field;
}

static void collect_fields(OutcomeFields *fields, Record *r) {
    FieldPlace *order = allocate((size_t)r->count * sizeof(*order));
    for (int j = 0; j < r->count; ++j) order[j] = (FieldPlace){r->fields[j].byte_offset, j};
    if (r->count) qsort(order, (size_t)r->count, sizeof(*order), memory_order);
    uint32_t *starts = allocate((size_t)r->count * sizeof(*starts));
    for (int k = 0; k < r->count; ++k) {
        Field field = r->fields[order[k].field];
        const OutcomeFields *part = outcome_fields(field.type);
        uint32_t offset = starts[order[k].field] = place(fields, part->layout);
        for (size_t j = 0; j < part->count; ++j) {
            OutcomeField leaf = part->items[j];
            leaf.slot += field.offset;
            leaf.offset += offset;
            append_field(fields, leaf);
        }
    }
    fields->starts = starts;
    if (!r->count) {
        fields->items[fields->count++] = (OutcomeField){.type = VOID};
        fields->layout.bytes = 1;
    }
    if (!outcome_align(fields->layout.bytes, fields->layout.alignment, &fields->layout.bytes))
        fatal("typed outcome layout overflow");
    if (!fields->managed && !fields->beyond && (fields->layout.bytes != r->bytes || fields->layout.alignment != r->alignment))
        fatal("typed outcome fields differ from the record layout");
}

const OutcomeFields *outcome_fields(Type type) {
    Record *r = record(type);
    if (r && r->outcome_fields) return r->outcome_fields;
    OutcomeFields *fields = allocate(sizeof(*fields));
    fields->layout.alignment = 1;
    fields->items = allocate(2 * (size_t)value_slots(type) * sizeof(*fields->items));
    if (scalar_payload(type)) {
        Type stored = unit_storage(type);
        place(fields, (OutcomePayload){(uint32_t)layout_size(stored, false), (uint32_t)layout_size(stored, true)});
        append_field(fields, (OutcomeField){.type = stored});
        fields->leaf = true;
        return fields;
    }
    if (text_payload(type) || (type & LIST)) {
        bool list = type & LIST;
        place(fields, (OutcomePayload){OUTCOME_CELL, OUTCOME_CELL});
        append_field(fields, (OutcomeField){.type = type, .kind = list ? OUTCOME_LIST : OUTCOME_TEXT});
        if (list) append_field(fields, (OutcomeField){.type = U64, .offset = place(fields, (OutcomePayload){OUTCOME_CELL, OUTCOME_CELL}),
                                                      .kind = OUTCOME_COUNT});
        fields->leaf = true;
        return fields;
    }
    if (!r) fatal("invalid native typed outcome field");
    collect_fields(fields, r);
    r->outcome_fields = fields;
    return fields;
}

OutcomePayload native_outcome_payload_layout(Type type) {
    if (type == VOID || type == NEVER) return (OutcomePayload){0, 1};
    Record *r = record(type);
    if (r && type >= 256 && !r->count) return (OutcomePayload){0, 1};
    if (!plain_outcome_payload(type)) {
        size_t bytes = layout_size(type, false), alignment = layout_size(type, true);
        if (bytes > UINT32_MAX || alignment > UINT32_MAX) fatal("typed outcome layout overflow");
        return (OutcomePayload){(uint32_t)bytes, (uint32_t)alignment};
    }
    return outcome_fields(type)->layout;
}

bool outcome_row_owns(OutcomeRow row) {
    for (size_t j = 0; j < row.count; ++j) {
        Type payload = row.items[j].payload;
        if (payload && plain_outcome_payload(payload) && outcome_fields(payload)->managed) return true;
    }
    return false;
}

void failure_fields(Buffer *fields, Type type, unsigned offset, const char *name) {
    if (type & TAINT) return;
    const OutcomeFields *layout = outcome_fields(type);
    if (layout->leaf) {
        FailureField field = {name, layout->items->type, offset};
        append(fields, &field, sizeof(field));
        return;
    }
    Record *r = record(type);
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        if (f.name && private_name(f.name)) continue;
        const char *part = f.name ? f.name->text : format("out%d", j);
        failure_fields(fields, f.type, offset + layout->starts[j],
                       name ? format("%s.%s", name, part) : part);
    }
}

static Type failure_record(Token *name, Reason reason) {
    static Type types[R_COUNT];
    if (types[reason]) return types[reason];
    Record *r = new_record(NULL, name);
    r->defined = true;
    value_slots(r->type);
    return types[reason] = r->type;
}

Type built_in_failure(Module *module, Token *name, unsigned family) {
    if (name->kind != NAME || find_record(module, name)) return UNKNOWN;
    for (Reason reason = P_OVERFLOW; reason < R_ABSENT; ++reason) {
        if (!is(name, reason_name(reason))) continue;
        if (family_mask(family) & (1u << reason)) return reason;
        if (reason != P_CUSTOM && reason != E_CUSTOM) return failure_record(name, reason);
    }
    return UNKNOWN;
}
