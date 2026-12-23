#include "check.h"
#include "native_target.h"

typedef struct RowShape {
    RowLayout *layout;
    struct RowShape *next;
} RowShape;

static size_t align_field(size_t offset, size_t alignment) {
    return (offset + alignment - 1) & ~(alignment - 1);
}

static Record *union_cells(Token *site, Type type) {
    Record *r = record(type);
    if (!r || !r->tag_type || r->destroyers || !scalar_payloads(r)) return NULL;
    value_slots(type);
    Field *cells = allocate((size_t)r->slots * sizeof(Field));
    for (int j = 0; j < r->slots; ++j) cells[j] = (Field){.type = r->flat[j]};
    Record *tuple = record(tuple_type(site, cells, r->slots));
    value_slots(tuple->type);
    return tuple;
}

static void describe_cells(Token *site, RowLeaf *leaves, Field field, unsigned column, size_t offset, bool top) {
    Type type = field.type;
    Record *r = record(type);
    Record *cells = top ? union_cells(site, type) : NULL;
    if (cells) {
        for (int j = 0; j < cells->count; ++j)
            leaves[j] = (RowLeaf){cells->fields[j].type, (uint16_t)column,
                                  (uint16_t)(offset + cells->fields[j].byte_offset), 0};
        return;
    }
    if (!r) {
        if (type & LIST) {
            if (record(list_leaf(type)) && record(list_leaf(type))->view_of) unsupported(site, "record collections inside collection rows");
        } else if (!integer(type) && !floating(type) && !owned_type(type) && unqualified(type) != BOOL)
            unsupported(site, "opaque values inside collection rows");
        *leaves = (RowLeaf){type, (uint16_t)column, (uint16_t)offset, field.shape};
        return;
    }
    if (r->view_of && callable_view_rule(type)) {
        *leaves = (RowLeaf){type, (uint16_t)column, (uint16_t)offset, 0};
        return;
    }
    if (r->tag_type || r->view_of || r->capability || r->destroyers)
        unsupported(site, "union, borrowed or linear values inside collection rows");
    if (!r->count) *leaves = (RowLeaf){U8, (uint16_t)column, (uint16_t)offset, 0};
    for (int j = 0; j < r->count; ++j) {
        Field child = r->fields[j];
        describe_cells(site, leaves + child.offset, child, column, offset + child.byte_offset, false);
    }
}

static unsigned row_block(Check *s, Record *r, uint8_t policy) {
    if (!policy) policy = r->row_layout;
    if (policy == ROW_SOA) return 0;
    if (policy == ROW_SIMD || policy == ROW_LINE) {
        size_t budget = policy == ROW_LINE ? target_line(s->program) : target_bytes(profile_level(target_profile(s)));
        size_t widest = 1;
        for (int j = 0; j < r->count; ++j) {
            size_t bytes = field_bytes(r->fields[j], false);
            if (bytes > widest) widest = bytes;
        }
        unsigned n = 1;
        while (widest * (2 * n) <= budget) n *= 2;
        return n;
    }
    if (policy > ROW_BLOCK + 28) error(r->name, "invalid row layout");
    if (policy >= ROW_BLOCK) return 1u << (policy - ROW_BLOCK);
    return 1;
}

static RowLayout *row_shape(Token *site, Record *r, unsigned block) {
    for (RowShape *shape = r->row_shapes; shape; shape = shape->next)
        if (shape->layout->block == block) return shape->layout;
    Record *cells = union_cells(site, r->type);
    if (cells) {
        RowLayout *layout = row_shape(site, cells, block);
        RowShape *shape = allocate(sizeof(*shape));
        *shape = (RowShape){layout, r->row_shapes};
        r->row_shapes = shape;
        return layout;
    }
    if (r->tag_type || r->view_of || r->capability || r->destroyers)
        error(site, "collection elements must be ordinary records or tuples");
    value_slots(r->type);
    if (r->borrows || r->links || r->pool) unsupported(site, "borrowed pointer fields inside collection rows");
    unsigned count = r->count ? (unsigned)r->count : 1;
    RowLayout *layout = allocate(row_layout_size(count, (unsigned)r->slots));
    layout->count = count;
    layout->slots = r->slots;
    layout->block = block;
    layout->quantum = r->alignment;
    RowLeaf *leaves = (RowLeaf *)(void *)(layout->columns + count);
    size_t span = layout->block ? layout->block : 1;
    bool physical = layout->block == 1 || (layout->block && r->reorder);
    for (int j = 0; j < r->count && physical; ++j) physical = !union_cells(site, r->fields[j].type);
    size_t offset = 0;
    for (unsigned j = 0; j < count; ++j) {
        Field field = r->count ? r->fields[j] : (Field){.type = U8};
        size_t width = field_bytes(field, false), alignment = field_bytes(field, true);
        Record *union_row = union_cells(site, field.type);
        if (union_row) {
            width = union_row->bytes;
            alignment = union_row->alignment;
            if (alignment > layout->quantum) layout->quantum = (uint32_t)alignment;
        }
        if (width > UINT16_MAX || alignment > ALLOCATION_ALIGNMENT)
            error(site, "row column exceeds the supported size or alignment");
        if (physical) offset = span * field.byte_offset;
        else if (layout->block) offset = align_field(offset, alignment);
        if (offset + span * width > MAX_HEAP) error(site, "aosoa block exceeds the maximum heap size");
        layout->columns[j] = (RowColumn){(uint32_t)offset, (uint16_t)width, (uint16_t)field.offset,
                                        (uint16_t)value_slots(field.type), (uint16_t)alignment};
        describe_cells(site, leaves + field.offset, field, j, 0, true);
        offset += span * width;
    }
    if (physical) offset = r->bytes * span;
    if (layout->block) offset = align_field(offset, layout->quantum);
    if (offset > MAX_HEAP - MANAGED_PREFIX) error(site, "aosoa block exceeds the maximum heap size");
    layout->pitch = (uint32_t)offset;
    for (int j = 0; j < r->slots; ++j) {
        RowLeaf leaf = leaves[j];
        if (leaf.shape) layout->inline_bytes += (uint32_t)array_payload(NULL, leaf.type, leaf.shape);
        else layout->managed += owned_type(leaf.type);
    }
    RowShape *shape = allocate(sizeof(*shape));
    *shape = (RowShape){layout, r->row_shapes};
    r->row_shapes = shape;
    return layout;
}

void require_row(Token *site, Record *r) {
    if (!r->row_shapes) row_shape(site, r, 1);
}

char *row_layout_data(Check *s, Token *site, Record *r, uint8_t policy) {
    return (char *)row_shape(site, r, row_block(s, r, policy));
}

void row_creation(Check *s, Instruction *op, Record *r, uint8_t policy, unsigned capacity) {
    op->op = ROW_NEW;
    op->contract = r;
    op->text = row_layout_data(s, op->token, r, policy);
    op->imm = capacity;
}

Instruction *row_instruction(Check *s, Token *t, Record *r, Opcode op, int dst, int a, int b, unsigned flags) {
    if (s->exclusive) {
        Instruction access = {.token = t, .op = op, .dst = dst, .a = a, .b = b, .imm = flags, .contract = r};
        observe_access(s, &access);
    }
    Instruction *instruction = emit(s, t, op, dst, a, b, flags);
    instruction->contract = r;
    return instruction;
}

void exact_row(Token *site, Type type, Type source) {
    Record *row = record(type);
    if (row && !row->tuple && !row->refinement && row != record(source))
        error(site, "collection element must be exactly %s, use a dynamic view for subclasses", record_name(row));
}

Ref row_value(Check *s, Node *n, Type expected) {
    Record *r = record(expected);
    Ref result = value(s, n, r && !r->tuple && !r->quantity && !r->refinement ? UNKNOWN : expected);
    exact_row(n->token, expected, result.type);
    return convert(s, n->token, result, expected, false);
}

Ref row_initializer(Check *s, Node *n, Type expected, uint8_t policy) {
    Node *outer = s->row_source;
    uint8_t layout = s->row_layout;
    s->row_source = n;
    s->row_layout = policy;
    Ref result = value(s, n, expected);
    s->row_source = outer;
    s->row_layout = layout;
    return result;
}

Ref layout_binding(Check *s, Token *site, Node *initializer, Ref source, uint8_t policy) {
    Record *r = row_record(source.type);
    if (!r) error(site, "a layout annotation requires a list of records or tuples");
    if (initializer && (initializer->kind == ARRAY || initializer->kind == COMPREHENSION)) return source;
    int dst = slots(s, site, 1);
    Instruction *make = emit(s, site, ROW_NEW, dst, 0, 0, 0);
    row_creation(s, make, r, policy, 0);
    fallible(s, row_instruction(s, site, r, ROW_EXTEND, dst, source.slot, 0, 0), ERROR);
    return reference(dst, source.type);
}
