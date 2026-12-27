#include "check.h"
#include "unit.h"
#include "arguments.h"
#include "links.h"
#include "query.h"
#include <stdlib.h>
#include <string.h>

enum { MAX_RECORDS = 4096, MAX_FIELDS = 1024 };

static Record *registry[MAX_RECORDS];
static unsigned registered;

static Type failure_types[R_COUNT];

void reset_records(void) {
    memset(registry, 0, sizeof(registry));
    memset(failure_types, 0, sizeof(failure_types));
    registered = 0;
}

Record *record(Type type) {
    if (vector_type(type)) return vector_record(type);
    if (type < 256 || (type & (LIST | TYPE_VARIABLE | POINTER_TYPE | SIZE_ARGUMENT)) || table_type(type)) return NULL;
    unsigned id = type >> 8;
    if (!id || id > registered) fatal("invalid record type");
    return registry[id - 1];
}

Record *find_record(Module *module, Token *name) {
    for (Record *r = module->records; r; r = r->next)
        if (is(name, r->name->text)) return r;
    for (Import *i = module->imports; i; i = i->next) {
        if (i->qualified || !i->module || !is(name, i->alias->text)) continue;
        for (Record *r = i->module->records; r; r = r->next) {
            if (!is(name, r->name->text)) continue;
            i->used = true;
            return r;
        }
    }
    return NULL;
}

Record *find_variant(Module *module, Token *name, int *index) {
    for (Record *r = module->records; r; r = r->next) {
        if (!r->tag_type) continue;
        for (int j = 0; j < r->count; ++j) {
            if (!is(name, r->fields[j].name->text)) continue;
            if (index) *index = j;
            return r;
        }
    }
    return NULL;
}

Record *new_record(Module *module, Token *name) {
    if (registered == MAX_RECORDS) error(name, "too many record and tuple types");
    Record *r = allocate(sizeof(Record));
    registry[registered++] = r;
    r->type = registered << 8;
    r->name = name;
    r->module = module;
    if (module) {
        if (find_record(module, name) || type_name(name->text))
            error(name, "duplicate type '%s'", name->text);
        r->next = module->records;
        module->records = r;
    }
    return r;
}

static bool same_shape(Record *r, Field *fields, int count) {
    if (!r->tuple || r->count != count) return false;
    for (int j = 0; j < count; ++j) {
        if (r->fields[j].type != fields[j].type) return false;
        Token *a = r->fields[j].name, *b = fields[j].name;
        if (a != b && (!a || !b || !is(a, b->text))) return false;
    }
    return true;
}

Type tuple_type(Token *t, Field *fields, int count) {
    for (int j = 0; j < count; ++j) {
        Record *item = record(list_leaf(fields[j].type));
        if (item && item->view_capture) unsupported(t, "storing a lambda that captures a function value or dynamic view");
        Token *name = fields[j].name;
        if (!!name != !!fields[0].name) error(t, "tuple elements must all be named or all positional");
        for (int k = 0; name && k < j; ++k)
            if (is(name, fields[k].name->text)) error(name, "duplicate tuple field");
    }
    for (unsigned j = 0; j < registered; ++j)
        if (same_shape(registry[j], fields, count)) return registry[j]->type;
    Record *r = new_record(NULL, t);
    r->defined = r->tuple = true;
    for (int j = 0; j < count; ++j)
        if (open_type(fields[j].type)) r->open_tuple = true;
    r->count = count;
    size_t bytes = sizeof(Field) * count;
    r->fields = allocate(bytes);
    if (bytes) memcpy(r->fields, fields, bytes);
    return r->type;
}

static size_t aligned(size_t n, size_t alignment) {
    return (n + alignment - 1) & ~(alignment - 1);
}

Record *const *record_types(unsigned *count) {
    *count = registered;
    return registry;
}

size_t field_bytes(Field field, bool alignment) {
    return field.shape ? fixed_bytes(field.type, field.shape, alignment) : layout_size(field.type, alignment);
}

size_t field_order(const Record *r, int *order) {
    unsigned counts[64] = {0};
    size_t size = 0;
    for (int j = 0; j < r->count; ++j) {
        ++counts[__builtin_ctzll(field_bytes(r->fields[j], true))];
        size += field_bytes(r->fields[j], false);
    }
    unsigned index = 0;
    for (unsigned k = 64; k--;) {
        unsigned n = counts[k];
        counts[k] = index;
        index += n;
    }
    for (int j = 0; j < r->count; ++j) {
        unsigned k = (unsigned)__builtin_ctzll(field_bytes(r->fields[j], true));
        order[counts[k]++] = j;
    }
    return aligned(size ? size : 1, r->alignment);
}

bool scalar_payloads(Record *r) {
    for (int i = 0; i < r->count; ++i) {
        Record *payload = record(r->fields[i].type);
        for (int j = 0; j < payload->count; ++j) {
            if (payload->fields[j].shape) return false;
            Type type = payload->fields[j].type;
            if (!integer(type) && !floating(type) && unqualified(type) != BOOL) return false;
        }
    }
    return true;
}

static void layout(Record *r, int depth) {
    if (r->slots) return;
    if (r->open_tuple || (r->application && r->application->open))
        error(r->name, "generic record requires concrete type arguments");
    if (!r->defined) error(r->name, "incomplete record declaration");
    if (r->active) error(r->name, "recursive record has no finite layout");
    if (depth > MAX_DEPTH) error(r->name, "nested record layout too deep");
    r->active = true;
    layout_pool(r);
    int slots_total = 0;
    r->alignment = 1;
    for (int i = 0; i < r->count; ++i) {
        Field *field = &r->fields[i];
        Record *child = record(field->type);
        if (child) {
            if (child->links) unsupported(field->name ? field->name : r->name, "a linked node stored by value");
            if (child->destroyers && !r->callable)
                unsupported(field->name ? field->name : r->name, "linear values inside aggregates");
            layout(child, depth + 1);
            if (child->pool && !r->pool) unsupported(r->name, "embedding a pool owner by value");
            if (child->height >= MAX_DEPTH) error(r->name, "nested record layout too deep");
            if (r->height <= child->height) r->height = child->height + 1;
        }
        if (!r->links && !r->pool && (pointer_type(field->type) || (child && child->borrow_count))) {
            if (pool_pointer(field->type))
                error(field->name ? field->name : r->name, "a borrowed pool owner cannot be stored in an aggregate");
            if (linked_pointer(field->type))
                error(field->name ? field->name : r->name, "a linked node pointer requires a reciprocal link field");
            if (pointer_type(field->type) && (field->type & OPTIONAL_POINTER))
                unsupported(field->name ? field->name : r->name, "optional pointer fields without links");
            if (r->tag_type) unsupported(field->name, "a borrowed pointer inside a union");
            r->borrow_count += child ? child->borrow_count : 1;
        }
        size_t alignment = field_bytes(*field, true);
        if (r->tag_type) {
            size_t bytes = child->count ? child->bytes : 0;
            Record *nested = child->count == 1 ? record(child->fields[0].type) : NULL;
            if (field->separate && (!nested || !nested->tag_type))
                error(field->name, "separate requires a single nested union payload");
            if (!field->separate && !r->fixed_tag && nested && nested->tag_type && !nested->fixed_tag) {
                bytes = nested->payload_size;
                alignment = nested->payload_alignment;
                if (nested->tag_bits > r->inner_bits) r->inner_bits = nested->tag_bits;
                field->merged = true;
            }
            if (bytes > r->bytes) r->bytes = bytes;
            field->offset = 1;
            int size = child->slots + !field->merged;
            if (size > slots_total) slots_total = size;
        } else {
            field->byte_offset = (uint32_t)aligned(r->bytes, alignment);
            r->bytes = field->byte_offset + field_bytes(*field, false);
            if (r->bytes > MAX_HEAP) error(r->name, "record exceeds the maximum object size");
            field->offset = slots_total;
            slots_total += child ? child->slots : 1;
        }
        if (alignment > r->alignment) r->alignment = alignment;
        if (slots_total > MAX_FIELDS) error(r->name, "too many fields in record layout");
    }
    if (r->tag_type) {
        r->payload_size = r->bytes;
        r->payload_alignment = r->alignment;
        if (!r->fixed_tag) {
            r->tag_bits = r->inner_bits;
            for (int n = r->count - 1; n; n >>= 1) ++r->tag_bits;
            if (r->tag_bits > 64 || r->inner_bits >= 64) error(r->name, "nested union tag exceeds 64 bits");
            r->tag_type = r->tag_bits <= 8 ? U8 : r->tag_bits <= 16 ? U16 : r->tag_bits <= 32 ? U32 : U64;
        }
        size_t tag = layout_size(r->tag_type, false);
        if (r->packed) r->alignment = 1;
        else if (tag > r->alignment) r->alignment = tag;
        size_t offset = aligned(tag, r->alignment);
        for (int j = 0; j < r->count; ++j) r->fields[j].byte_offset = (uint32_t)offset;
        r->bytes += offset;
    } else if (r->reorder) {
        int *order = allocate(sizeof(*order) * (size_t)r->count);
        r->bytes = field_order(r, order);
        size_t offset = 0;
        for (int j = 0; j < r->count; ++j) {
            Field *field = r->fields + order[j];
            field->byte_offset = (uint32_t)offset;
            offset += field_bytes(*field, false);
        }
    }
    r->bytes = aligned(r->bytes ? r->bytes : 1, r->alignment);
    if (r->bytes > MAX_HEAP) error(r->name, "record exceeds the maximum object size");
    r->slots = slots_total ? slots_total : 1;
    r->flat = allocate(sizeof(Type) * r->slots);
    if (!slots_total) r->flat[0] = U8;
    if (r->tag_type) {
        r->flat[0] = r->tag_type;
        Type payload = scalar_payloads(r) ? U64 : UNION_SLOT;
        for (int i = 1; i < r->slots; ++i) r->flat[i] = payload;
        r->active = false;
        return;
    }
    for (int i = 0; i < r->count; ++i) {
        Field field = r->fields[i];
        Record *child = record(field.type);
        if (child) memcpy(r->flat + field.offset, child->flat, sizeof(Type) * child->slots);
        else r->flat[field.offset] = field.type;
        if (!field.shape && (!child || !child->inline_sizes)) continue;
        if (!r->inline_sizes) r->inline_sizes = allocate((size_t)r->slots * sizeof(uint32_t));
        if (child) memcpy(r->inline_sizes + field.offset, child->inline_sizes, (size_t)child->slots * sizeof(uint32_t));
        else r->inline_sizes[field.offset] = field.shape;
    }
    if (r->borrow_count) layout_borrows(r);
    if (r->links) layout_links(r);
    r->active = false;
}

int value_slots(Type type) {
    Record *r = record(type);
    if (!r) return 1;
    layout(r, 0);
    return r->slots;
}

size_t layout_size(Type type, bool alignment) {
    if (pointer_type(type)) return 8;
    type = unqualified(type);
    if (owned_type(type)) return alignment ? 8 : SLOT_SIZE;
    if (integer(type)) return width(type) / 8;
    if (type == BOOL) return 1;
    if (floating(type)) return type == F32 ? 4 : 8;
    Record *r = record(type);
    if (!r) fatal("invalid value layout");
    layout(r, 0);
    return alignment ? r->alignment : r->bytes;
}

/* Built-in reasons have no fields. Their usual family travels as a
 * reason code; the other family uses a nominal, empty alternative. */
static Type failure_record(Token *name, Reason reason) {
    if (failure_types[reason]) return failure_types[reason];
    Record *r = new_record(NULL, name);
    r->defined = true;
    value_slots(r->type);
    return failure_types[reason] = r->type;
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

Token *constructed_name(const Node *failure) {
    const Node *argument = failure->b, *made = argument ? argument->a : NULL;
    if (!made || argument->next || argument->name || argument->mode || made->kind != CALL || made->b ||
        made->a->kind != IDENT || made->a->type || is(made->a->token, "str")) return NULL;
    return made->a->token;
}

Type constructed_failure(Module *module, Token *name, unsigned family) {
    int variant;
    return resolve(module, name) || find_variant(module, name, &variant) ? UNKNOWN : built_in_failure(module, name, family);
}

bool plain_outcome_payload(Type type) {
    Type scalar = unit_storage(type);
    if (integer(scalar) || floating(scalar) || unqualified(scalar) == BOOL) return true;
    Record *r = record(type);
    if (!r || r->quantity || r->view_of || r->tag_type || r->worker || r->task || r->capability ||
        r->destroyers || r->constrained || r->invariants || vector_type(type)) return false;
    value_slots(type);
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].shape || !plain_outcome_payload(r->fields[j].type)) return false;
    return true;
}

bool native_outcome_row_list(Type type) {
    if (!(type & LIST) || list_depth(type) != 1 || pointer_type(type) || table_type(type)) return false;
    Type item = element(type);
    Record *r = record(item);
    if (!r || r->view_of || r->borrows || r->links || r->pool) return false;
    if (plain_outcome_payload(item)) return true;
    if (!r->count || r->packed || r->reorder || r->tag_type || r->quantity || r->worker || r->task ||
        r->capability || r->destroyers || r->constrained || r->invariants || vector_type(item)) return false;
    // A whole header is a scalar physical word when its immutable origin
    // is proved. Nested managed fields need their own layout proof.
    for (int j=0;j<r->count;++j) {
        Field field=r->fields[j];
        bool self=list_depth(field.type)==1 && element(field.type)==item;
        if (field.shape || !(plain_outcome_payload(field.type) || self ||
            (string(field.type) && !text_view_type(field.type)))) return false;
    }
    return true;
}

bool native_outcome_payload_supported(Type type) {
    if (string(type) || native_outcome_list_payload(type) || plain_outcome_payload(type)) return true;
    Record *r = record(type);
    if (!r || r->packed || r->reorder || r->quantity || r->view_of || r->tag_type || r->worker ||
        r->task || r->capability || r->destroyers || r->constrained || r->invariants || vector_type(type))
        return false;
    value_slots(type);
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].shape || !native_outcome_payload_supported(r->fields[j].type)) return false;
    return true;
}

bool risc_outcome_payload_supported(Type type) {
    if (plain_outcome_payload(type)) return true;
    if (!native_outcome_payload_supported(type)) return false;
    if (string(type)) return !text_view_type(type);
    Record *r = record(type);
    if (!r) return false;
    for (int j = 0; j < r->count; ++j)
        if (!risc_outcome_payload_supported(r->fields[j].type)) return false;
    return true;
}

bool managed_outcome_payload(Type type) {
    return string(type) || native_outcome_list_payload(type) ||
           (!plain_outcome_payload(type) && native_outcome_payload_supported(type));
}

static OutcomePayload native_outcome_field_layout(Type type) {
    if (string(type)) return (OutcomePayload){WHOLE_SLOT_SIZE, WHOLE_SLOT_SIZE};
    if (native_outcome_list_payload(type)) return (OutcomePayload){2 * WHOLE_SLOT_SIZE, WHOLE_SLOT_SIZE};
    return native_outcome_payload_layout(type);
}

unsigned native_outcome_field_offset(Type type, int field) {
    Record *r = record(type);
    if (!r || field < 0 || field >= r->count) fatal("invalid native outcome field");
    if (!managed_outcome_payload(type)) return r->fields[field].byte_offset;
    size_t offset = 0;
    for (int j = 0; j <= field; ++j) {
        OutcomePayload child = native_outcome_field_layout(r->fields[j].type);
        offset = aligned(offset, child.alignment);
        if (offset > UINT32_MAX) fatal("native outcome field offset overflow");
        if (j == field) return (unsigned)offset;
        offset += child.bytes;
    }
    fatal("invalid native outcome field index");
}

OutcomePayload native_outcome_payload_layout(Type type) {
    if (type == VOID || type == NEVER) return (OutcomePayload){0, 1};
    Record *r = record(type);
    if (r && type >= 256 && !r->count) return (OutcomePayload){0, 1};
    if (r && managed_outcome_payload(type)) {
        size_t bytes = 0, align = 1;
        for (int j = 0; j < r->count; ++j) {
            OutcomePayload child = native_outcome_field_layout(r->fields[j].type);
            if (child.alignment > align) align = child.alignment;
            bytes = aligned(bytes, child.alignment) + child.bytes;
        }
        bytes = aligned(bytes, align);
        if (bytes > UINT32_MAX) fatal("native outcome payload layout overflow");
        return (OutcomePayload){(uint32_t)bytes, (uint32_t)align};
    }
    size_t bytes = layout_size(type, false), align = layout_size(type, true);
    if (bytes > UINT32_MAX || align > UINT32_MAX) fatal("typed outcome layout overflow");
    return (OutcomePayload){(uint32_t)bytes, (uint32_t)align};
}

bool large_value(Type type) {
    if (vector_type(type)) return false;
    return (type & LIST) || table_type(type) || (string(type) && !text_view_type(type)) ||
           (record(type) && layout_size(type, false) > 16);
}

const char *record_name(Record *r) {
    if (r->callable && r->callable->owner) return format("lambda %u:%u", r->name->line, r->name->column);
    if (r->callable) return format("fn %s", r->name->text);
    if (r->view_of && callable_view_rule(r->type)) return record_name(r->view_of);
    if (r->view_of) return format("dyn %s", record_name(r->view_of));
    if (r->open_tuple || (r->application && !generic_record(r))) return pattern_name(NULL, r->type);
    if (!r->tuple) return r->name->text;
    layout(r, 0);
    Buffer b = {0};
    append(&b, "(", 1);
    for (int i = 0; i < r->count; ++i) {
        Field field = r->fields[i];
        if (i) append(&b, ", ", 2);
        const char *name = type_string(field.type);
        append(&b, name, strlen(name));
        if (field.name) {
            append(&b, " ", 1);
            append(&b, field.name->text, field.name->length);
        }
    }
    append(&b, ")", 2);
    return (char *)b.data;
}

static bool contains_text_views(Type type, unsigned depth) {
    if (depth == MAX_DEPTH) return true;
    if (text_view_type(list_leaf(type))) return true;
    Record *r = record(list_leaf(type));
    if (!r) return false;
    for (int j = 0; j < r->count; ++j)
        if (contains_text_views(r->fields[j].type, depth + 1)) return true;
    return false;
}

bool type_contains_text_views(Type type) {
    return contains_text_views(type, 0);
}

Ref field_ref(Ref v, Field field) {
    Ref result = reference(v.slot + field.offset, field.type | (v.type & TAINT));
    result.shape = field.shape;
    if (type_contains_text_views(result.type)) inherit_text_view_origins(&result, v);
    return result;
}

Ref variant_source(Check *s, Node *n, Type expected) {
    Node *outer = s->variant_source;
    s->variant_source = n;
    Ref result = value(s, n, expected);
    s->variant_source = outer;
    return result;
}

Ref variant_key(Check *s, Token *t, Ref v) {
    Record *r = record(v.type);
    Ref tag = reference(v.slot, r->tag_type | (v.type & TAINT));
    if (!v.merged) return tag;
    if (r->tag_bits >= 64) fatal("invalid merged tag width");
    uint64_t mask = (UINT64_C(1) << r->tag_bits) - 1;
    return math_op(s, t, BIT_AND, tag, constant(s, t, tag.type, mask));
}

Ref variant_test(Check *s, Token *t, Ref v, int index) {
    Record *r = record(v.type);
    Ref tag = variant_key(s, t, v);
    if (r->inner_bits) {
        uint64_t mask = maximum(tag.type) & (UINT64_MAX << r->inner_bits);
        tag = math_op(s, t, BIT_AND, tag, constant(s, t, tag.type, mask));
    }
    return compare(s, t, EQ, tag, constant(s, t, tag.type, r->fields[index].tag << r->inner_bits));
}

Ref variant_payload(Check *s, Token *t, Ref v, int index) {
    Record *r = record(v.type);
    Field field = r->fields[index];
    if (!field.merged) return field_ref(v, field);
    Record *payload = record(field.type);
    int dst = slots(s, t, payload->slots);
    uint64_t mask = (UINT64_C(1) << r->inner_bits) - 1;
    Ref bits = constant(s, t, r->tag_type, mask);
    emit(s, t, MATH, dst, v.slot, bits.slot, r->tag_type | (BIT_AND << 8));
    for (int j = 1; j < payload->slots; ++j)
        emit(s, t, COPY, dst + j, v.slot + j, 0, payload->flat[j]);
    return reference(dst, field.type | (v.type & TAINT));
}

static void clone_fields(Check *s, Token *t, Ref v) {
    Record *r = record(v.type);
    Record *row = row_record(v.type);
    if (row) fallible(s, row_instruction(s, t, row, ROW_CLONE, v.slot, v.slot, 0, 0), ERROR);
    else if (sequence(v.type) || table_type(v.type)) fallible(s, emit(s, t, CLONE, v.slot, v.slot, 0, v.type), ERROR);
    if (!r) return;
    for (int j = 0; j < r->count; ++j) {
        Label *next = NULL;
        if (r->tag_type) {
            next = label();
            jump(s, t, IF_FALSE, variant_test(s, t, v, j).slot, next);
        }
        Field field = r->fields[j];
        Ref part = r->tag_type ? variant_payload(s, t, v, j) : field_ref(v, field);
        clone_fields(s, t, part);
        if (field.merged) {
            for (int k = 1; k < value_slots(part.type); ++k)
                emit(s, t, COPY, v.slot + k, part.slot + k, 0, UNION_SLOT);
        }
        if (next) bind_label(s, next);
    }
}

// Plain products can be cloned leaf by leaf directly into their final
// slots. Do not create a shallow owning intermediate before cloning text.
// Tagged products still need the active-variant-aware clone below.
static bool direct_product_clone(Record *r) {
    if (!r || r->tag_type || r->capability || r->generator || r->task ||
        r->view_of || r->callable || r->packed || r->worker || r->destroyers ||
        r->quantity || r->constrained || r->invariants || vector_type(r->type)) return false;
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        if (f.merged || f.shape) return false;
        Record *child = record(f.type);
        if (child ? !direct_product_clone(child) :
            !(string(f.type) || native_outcome_scalar_list(f.type) || integer(f.type) ||
              floating(f.type) || unqualified(f.type) == BOOL)) return false;
    }
    return true;
}

static void clone_product_into(Check *s, Token *t, Ref dst, Ref src) {
    Record *r = record(src.type);
    if (r) {
        for (int j = 0; j < r->count; ++j)
            clone_product_into(s, t, field_ref(dst, r->fields[j]), field_ref(src, r->fields[j]));
    } else if (string(src.type) || native_outcome_scalar_list(src.type)) {
        fallible(s, emit(s, t, CLONE, dst.slot, src.slot, 0, src.type), ERROR);
    } else emit(s, t, COPY, dst.slot, src.slot, 0, src.type);
}

Ref snapshot(Check *s, Token *name, Ref input, bool clone) {
    if (clone && input.shape) {
        Ref copy = fixed_copy(s, name, input, input.shape);
        if (string(copy.type)) {
            copy.type = whole_text_type(copy.type);
            copy.access = TEXT_WRITE;
            copy.text_view = false;
            copy.text_persistent = false;
            copy.text_local_borrow = false;
            copy.text_owner = 0;
        }
        return copy;
    }
    if (clone && record(input.type) && record(input.type)->capability)
        error(name, "cannot clone an opaque capability");
    if (clone && linear(input.type)) error(name, "cannot copy a linear value");
    Type cell = element(input.type);
    // A homogeneous scalar list has no recursively managed element fields.
    // Clone directly into independent storage, just as for a whole string or
    // table. A temporary shallow snapshot would introduce an unnecessary
    // retain and obscure the compiler's single-owner proof.
    bool plain_list = list_depth(input.type) == 1 && !view_list(input.type) &&
                      (integer(cell) || floating(cell) || unqualified(cell) == BOOL);
    if (clone && (table_type(input.type) || plain_list || nested_scalar_list_type(input.type) ||
                  native_header_list_type(input.type))) {
        int dst = slots(s, name, 1);
        fallible(s, emit(s, name, CLONE, dst, input.slot, 0, input.type), ERROR);
        return reference(dst, input.type);
    }
    if (clone && string(input.type)) {
        int dst = slots(s, name, 1);
        Type whole = whole_text_type(input.type);
        fallible(s, emit(s, name, CLONE, dst, input.slot, 0, whole), ERROR);
        Ref result = reference(dst, whole);
        result.access = TEXT_GROW;
        return result;
    }
    int dst = slots(s, name, value_slots(input.type));
    if (clone && !input.merged && direct_product_clone(record(input.type))) {
        Ref result = input;
        result.slot = dst;
        clone_product_into(s, name, result, input);
        return result;
    }
    emit(s, name, COPY, dst, input.slot, 0, input.type);
    if (input.merged && record(input.type) && record(input.type)->tag_type) {
        Ref tag = variant_key(s, name, input);
        emit(s, name, COPY, dst, tag.slot, 0, tag.type);
        input.merged = false;
    }
    input.slot = dst;
    if (clone) {
        clone_fields(s, name, input);
        if (string(input.type)) {
            input.access = TEXT_GROW;
            input.text_view = false;
            input.text_persistent = false;
            input.text_local_borrow = false;
            input.text_owner = 0;
        }
    }
    return input;
}

int lookup_field(Record *r, Token *name) {
    if (name->kind == NUMBER && r->tuple) {
        char *end;
        unsigned long position = strtoul(name->text, &end, 10);
        if (*end || position >= (unsigned long)r->count) error(name, "tuple position out of range");
        return (int)position;
    }
    for (int i = 0; i < r->count; ++i)
        if (r->fields[i].name && is(name, r->fields[i].name->text)) return i;
    return -1;
}

Type stored_type(Check *s, Node *n) {
    Token *path[MAX_DEPTH];
    int count = 0;
    while (n->kind == FIELD) {
        if (count == MAX_DEPTH) error(n->token, "field path too deep");
        path[count++] = n->name;
        n = n->a;
    }
    Type type;
    if (n->kind == INDEX) {
        Type base = stored_type(s, n->a);
        if (count ? !row_record(base) : !(base & LIST) || !(base & LIST_LEVELS) || !record(list_leaf(base)))
            return UNKNOWN;
        type = element(base);
    } else {
        Variable *v = n->kind == IDENT ? lookup(s, n->token, false) : NULL;
        if (!v) return UNKNOWN;
        type = v->ref.type;
    }
    while (count) {
        Record *r = record(type);
        if (!r || r->capability || r->tag_type) return UNKNOWN;
        int index = lookup_field(r, path[--count]);
        if (index < 0) return UNKNOWN;
        type = r->fields[index].type | (type & TAINT);
    }
    return type;
}

static int field_index(Record *r, Token *name) {
    int index = lookup_field(r, name);
    if (index < 0) error(name, "no field '%s' on %s", name->text, record_name(r));
    return index;
}

Ref field_value(Check *s, Ref base, Token *name) {
    Record *r = record(base.type);
    if (!r) error(name, "expected a tuple or record receiver");
    if (r->capability) error(name, "opaque capability has no public fields");
    if (r->tag_type) error(name, "use match to access a union payload");
    layout(r, 0);
    Field field = r->fields[field_index(r, name)];
    if (!r->tuple && field.scope != s->module && private_name(field.name))
        error(name, "private field '%s'", name->text);
    if (s->program->querying && !r->tuple && field.name)
        query_reference(s->program, s->instance, name, field.name, field.type);
    return field_ref(base, field);
}

Ref aggregate(Check *s, Node *n, Record *r) {
    Token *t = n->token;
    if (r && r->pool) error(t, "a pool owner must be created in a fresh named binding");
    if (r && r->links) error(t, "a linked node must be initialized with new");
    if (r && r->tag_type) error(t, "construct %s using a variant", r->name->text);
    Function *model = generic_record(r) ? record_signature(r) : NULL;
    Type *bindings = model ? allocate(model->scheme->count * sizeof(Type)) : NULL;
    Node **pending = NULL;
    Token **labels = model && s->program->querying ? allocate((size_t)model->count * sizeof(Token *)) : NULL;
    Node *arguments = n->kind == TUPLE ? n->a : n->b;
    Ref *values = allocate(MAX_ARGS * sizeof(Ref));
    Field *fields = r ? r->fields : allocate(MAX_ARGS * sizeof(Field));
    if (r && r->open_tuple) {
        fields = allocate((size_t)r->count * sizeof(Field));
        memcpy(fields, r->fields, (size_t)r->count * sizeof(Field));
    }
    Record *base = r && r->base ? base_constructor(r, t) : NULL;
    int prefix = base ? base->count : 0;
    int count = prefix;
    Arguments cursor = {.next = arguments};
    uint64_t spread = 0;
    while (next_argument(s, &cursor, NULL)) {
        Node *arg = cursor.arg;
        if (cursor.list) error(arg->token, "a list or slice can spread only into a typed rest parameter");
        int j = r && !r->tuple && cursor.name ? field_index(r, cursor.name) : count;
        if (j >= MAX_ARGS || (r && j >= r->count)) error(arg->token, "too many fields");
        if (r && r->tuple && arg->name) {
            if (fields[j].name && !is(arg->name, fields[j].name->text))
                error(arg->name, "expected tuple field '%s' in this position", fields[j].name->text);
            for (Node *other = arguments; other != arg; other = other->next)
                if (other->name && is(arg->name, other->name->text)) error(arg->name, "duplicate tuple field");
        }
        if (j < prefix) error(arg->token, "field is initialized by the base constructor");
        uint64_t bit = UINT64_C(1) << j;
        bool provided = values[j].type || (pending && pending[j]);
        if (provided && !(spread & bit)) error(arg->token, "duplicate field argument");
        if (cursor.name && cursor.value.type) spread |= bit;
        else spread &= ~bit;
        if (r && !r->tuple && fields[j].scope != s->module && private_name(fields[j].name))
            error(arg->token, "cannot construct a record with a private field");
        if (labels) labels[j] = arg->name;
        else if (s->program->querying && r && !r->tuple && arg->name)
            query_reference(s->program, s->instance, arg->name, fields[j].name, fields[j].type);
        Type expected = r ? fields[j].type : UNKNOWN;
        if (r && r->open_tuple && open_type(expected)) {
            Record *nested = record(expected);
            if (cursor.value.type || arg->a->kind != TUPLE || !nested || !nested->open_tuple) expected = UNKNOWN;
        }
        uint32_t shape = r ? fields[j].shape : 0;
        bool infer = model && open_type(expected);
        if (infer) {
            TypePattern pattern = model->scheme->parameters[j];
            expected = UNKNOWN;
            if (!cursor.value.type) {
                if (pattern.variable || arg->a->kind == CALL || arg->a->kind == ARRAY ||
                    arg->a->kind == TABLE_LITERAL || arg->a->kind == TUPLE)
                    expected = argument_context(model, j, bindings, arg->a);
                bool shared = pattern.variable && model->scheme->formals[variable_index(pattern.variable)].shared;
                bool simple = (literal(arg->a) && !is(arg->a->token, "none")) ||
                              (arg->a->kind == ARRAY && !arg->a->a);
                if (!shape && !expected && (empty_table(arg->a) || (shared && simple))) {
                    if (!pending) pending = allocate((size_t)model->count * sizeof(Node *));
                    pending[j] = arg;
                    if (!provided) ++count;
                    continue;
                }
            }
        }
        Ref v;
        if (shape & SHAPE_VARIABLE) {
            v = cursor.value.type ? convert(s, arg->token, cursor.value, expected, false) :
                                    parameter_value(s, arg->a, expected, shape);
            require_shape(s, arg->token, model->params[j], &v, bindings);
            if (cursor.value.type || arg->a->kind != ARRAY)
                v = fixed_copy(s, arg->token, v, v.shape);
        } else if (cursor.value.type) {
            v = convert(s, arg->token, cursor.value, expected, false);
            if (shape) v = fixed_copy(s, arg->token, v, shape);
        } else if (shape && !expected) {
            if (arg->a->kind == ARRAY) v = literal_list(s, arg->a, UNKNOWN, shape, ROW_DEFAULT);
            else {
                Ref source = value(s, arg->a, UNKNOWN);
                if (!(source.type & LIST)) error(arg->token, "cannot infer a fixed array element type");
                v = fixed_copy(s, arg->token, source, shape);
            }
        } else if (shape) v = fixed_value(s, arg->a, expected, shape, ROW_DEFAULT);
        else v = value(s, arg->a, expected);
        if (infer) check_argument(s, model, j, v.type, bindings, arg->token);
        if (!infer && expected && string(expected) && !text_view_type(expected) && text_view_type(v.type))
            error(arg->token, "string view cannot be stored in a whole string field; use copy(view)");
        if (record(v.type) && record(v.type)->capability)
            error(arg->token, "cannot store a scoped capability in an aggregate");
        if (!provided) ++count;
        values[j] = snapshot(s, arg->token, v, false);
        Type field_type = pointer_type(v.type) ? v.type & ~INDEX_POINTER : v.type;
        if (!r) fields[j] = (Field){.name = arg->name, .type = field_type};
        else if (r->open_tuple) fields[j].type = field_type;
    }
    if (r && !model && count < r->count)
        for (int j = prefix; j < r->count; ++j) {
            if (values[j].type || !fields[j].initial) continue;
            Node *initial = fields[j].initial;
            if (continuation_type(s->program, fields[j].type) ||
                (s->program->continuation_queue && fields[j].type == s->program->continuation_queue->type)) {
                values[j] = continuation_type(s->program, fields[j].type) ? continuation_none(s, initial->token) :
                            reference(slots(s, initial->token, 1), fields[j].type);
                if (!continuation_type(s->program, fields[j].type))
                    emit(s, initial->token, CONSTANT, values[j].slot, 0, 0, 0);
                ++count;
                continue;
            }
            Ref v = initial->kind == ARRAY ? value(s, initial, fields[j].type) :
                    convert(s, initial->token, value(s, initial, fields[j].type), fields[j].type, false);
            values[j] = snapshot(s, initial->token, v, false);
            ++count;
        }
    if (r && count != r->count) error(t, "missing field in %s construction", record_name(r));
    if (model) {
        if (pending) {
            Type *types = allocate((size_t)model->count * sizeof(Type));
            literal_arguments(s, model, pending, &(Extras){0}, bindings, values, types);
        }
        for (unsigned j = 0; j < model->scheme->count; ++j)
            if (!bindings[j]) error(t, "cannot infer type argument '%s' for %s",
                                    model->scheme->formals[j].name->text, r->name->text);
        r = record(apply_type(t, r, bindings, model->scheme->count));
        for (int j = prefix; j < count; ++j) {
            Record *given = record(values[j].type);
            if (given && given->callable && callable_view_rule(r->fields[j].type))
                values[j] = convert(s, t, values[j], r->fields[j].type, false);
        }
        if (labels) {
            for (int j = 0; j < count; ++j)
                if (labels[j]) query_reference(s->program, s->instance, labels[j], fields[j].name, r->fields[j].type);
        }
    }
    if (!r || r->open_tuple) r = record(tuple_type(t, fields, count));
    layout(r, 0);
    int dst = slots(s, t, r->slots);
    if (base) {
        Ref parent = initialize_base(s, t, base);
        if (prefix) emit(s, t, COPY, dst, parent.slot, 0, base->type)->persistent_owner_copy = true;
    }
    if (!r->count) emit(s, t, CONSTANT, dst, 0, 0, 0);
    for (int j = prefix; j < count; ++j) {
        Ref v = values[j];
        emit(s, t, COPY, dst + r->fields[j].offset, v.slot, 0, v.type)->persistent_owner_copy = true;
    }
    Ref object = reference(dst, r->type);
    for (int j = prefix; j < count; ++j) inherit_text_view_origins(&object, values[j]);
    if (r->constrained) check_object(s, t, object, values);
    return object;
}

Ref variant_value(Check *s, Node *n, Record *r, int index, Type expected) {
    Token *t = n->token;
    if (generic_record(r) && expected && !open_type(expected) && record_model(record(expected)) == r)
        r = record(expected);
    Ref payload = aggregate(s, n, record(r->fields[index].type));
    if (generic_record(r)) {
        RecordApplication *a = record(payload.type)->application;
        r = record(apply_type(t, r, a->arguments, a->count));
    }
    int dst = slots(s, t, value_slots(r->type));
    Field field = r->fields[index];
    if (s->program->querying && n->kind != PROPERTY) {
        Token *name = n->kind == METHOD ? n->name : n->a->token;
        query_reference(s->program, s->instance, name, field.name, r->type);
    }
    uint64_t tag = field.tag << r->inner_bits;
    if (field.merged) {
        Ref outer = constant(s, t, r->tag_type, tag);
        emit(s, t, MATH, dst, outer.slot, payload.slot, r->tag_type | (BIT_OR << 8));
        for (int j = 1; j < value_slots(payload.type); ++j)
            emit(s, t, COPY, dst + j, payload.slot + j, 0, UNION_SLOT);
    } else {
        emit(s, t, CONSTANT, dst, 0, 0, tag);
        emit(s, t, COPY, dst + 1, payload.slot, 0, payload.type);
    }
    for (int j = !field.merged + value_slots(payload.type); j < r->slots; ++j) {
        if (r->flat[j] == UNION_SLOT) emit(s, t, COPY, dst + j, 0, 0, UNION_SLOT);
        else emit(s, t, CONSTANT, dst + j, 0, 0, 0);
    }
    return reference(dst, r->type);
}

Ref measure_value(Check *s, Node *n) {
    Type type = concrete_type(s, n->token, n->type);
    uint32_t shape = 0;
    if (!type && s->program->has_views && n->a->kind == IDENT) {
        Variable *v = lookup(s, n->a->token, false);
        Record *r = v ? record(list_leaf(v->ref.type)) : NULL;
        if (r && r->view_of) type = lookup(s, n->a->token, true)->ref.type;
    }
    if (!type) {
        Instance scratch = {.function = s->instance->function, .slots = s->instance->slots};
        Check check = *s;
        check.instance = &scratch;
        check.unevaluated = true;
        check.handler = NULL;
        check.handled = 0;
        Ref operand = value(&check, n->a, UNKNOWN);
        type = operand.type;
        shape = operand.shape;
        if (s->proving) s->proof_remaining = check.proof_remaining;
    }
    if (type == VOID) error(n->token, "void has no value layout");
    if (record(type) && record(type)->capability) error(n->token, "opaque capability has no public layout");
    bool align = is(n->token, "alignof");
    return constant(s, n->token, U64, shape ? fixed_bytes(type, shape, align) : layout_size(type, align));
}
