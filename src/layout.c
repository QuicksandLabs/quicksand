#include "compiler.h"
#include "generic.h"
#include "native_ops.h"
#include "native_target.h"
#include "rows.h"
#include "table_layout.h"

static size_t round_to(size_t n, size_t alignment) {
    return (n + alignment - 1) & ~(alignment - 1);
}

static void span(size_t offset, size_t size, size_t line) {
    if (size) {
        size_t first = offset / line, last = (offset + size - 1) / line;
        printf("   line %zu", first);
        if (last != first) printf("..%zu", last);
    }
}

static void dimensions(size_t size, size_t alignment, size_t padding, size_t line) {
    printf("   %zu bytes   alignment %zu   padding %zu", size, alignment, padding);
    span(0, size, line);
    putchar('\n');
}

static void component(const char *name, const char *type, size_t offset, size_t size, size_t line) {
    printf("  %s %s   offset %zu   size %zu", name, type, offset, size);
    span(offset, size, line);
    putchar('\n');
}

static const char *field_type(Field f) {
    if (!f.shape) return type_string(f.type);
    return format("%s[%u]", type_string(string(f.type) ? f.type : element(f.type)), (unsigned)f.shape);
}

static void union_layout(Record *r, size_t line) {
    size_t tag = layout_size(r->tag_type, false);
    printf("union %s%s", type_string(r->type), r->packed ? " packed" : "");
    dimensions(r->bytes, r->alignment, r->bytes - tag - r->payload_size, line);
    component("tag", type_string(r->tag_type), 0, tag, line);
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        Record *payload = record(f.type);
        size_t size = payload->count ? payload->bytes : 0;
        if (f.merged) size = record(payload->fields[0].type)->payload_size;
        printf("  %s   tag ", f.name->text);
        if (r->fixed_tag && !unsigned_type(r->tag_type))
            printf("%jd", (intmax_t)(int64_t)f.tag);
        else printf("%ju", (uintmax_t)(f.tag << r->inner_bits));
        if (f.merged) printf("   merged %u low bits", r->inner_bits);
        printf("   offset %u   size %zu", f.byte_offset, size);
        span(f.byte_offset, size, line);
        putchar('\n');
        if (f.merged) continue;
        for (int k = 0; k < payload->count; ++k) {
            Field part = payload->fields[k];
            component(format("  %s", part.name->text), field_type(part),
                      f.byte_offset + part.byte_offset, field_bytes(part, false), line);
        }
    }
}

static void structure_layout(Record *r, size_t line) {
    if (r->tag_type) {
        union_layout(r, line);
        return;
    }
    size_t used = 0;
    for (int j = 0; j < r->count; ++j) used += field_bytes(r->fields[j], false);
    const char *kind = r->tuple ? "tuple" : r->plain ? "struct" : r->dataclass ? "dataclass" : "class";
    printf("%s %s%s", kind, type_string(r->type), r->reorder ? " reordered" : "");
    dimensions(r->bytes, r->alignment, r->bytes - used, line);
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        component(f.name ? f.name->text : format(".%d", j), field_type(f), f.byte_offset,
                  field_bytes(f, false), line);
    }
}

static void result_layout(Instance *i, size_t line) {
    Function *f = i->function;
    unsigned outcomes = f->outcomes | i->outcomes;
    if (f->implicit || !outcomes || !i->result || (i->result == NEVER && !typed_outcome_return(i))) return;
    if (typed_outcome_return(i)) {
        OutcomeRow row = i->outcome_result.count ? i->outcome_result : f->outcome_row;
        OutcomePayload success = native_outcome_payload_layout(i->result), failure = {0, 1};
        if (record(i->result) && managed_outcome_payload(i->result))
            success = (OutcomePayload){(uint32_t)layout_size(i->result, false), (uint32_t)layout_size(i->result, true)};
        for (size_t j = 0; j < row.count; ++j) {
            OutcomeAlternative item = row.items[j];
            OutcomePayload payload = item.payload ? native_outcome_payload_layout(item.payload) :
                (OutcomePayload){i->exported ? 4u : 0u, i->exported ? 4u : 1u};
            if (!outcome_payload_union(&failure, payload)) fatal("invalid reported outcome union");
        }
        OutcomeLayout layout;
        if (!outcome_layout(success, failure, outcomes, false, &layout)) fatal("invalid reported outcome layout");
        printf("result %s   %s   %s   flat %u bytes   alignment %u   payload offset %u\n",
               f->name->text, type_string(i->result), i->outcome_register ? "native register tag and payload" :
               "native tag and caller-owned failure payload", layout.bytes, layout.alignment, layout.payload_offset);
        for (size_t j = 0; j < row.count; ++j) {
            OutcomeAlternative item = row.items[j];
            if (!item.payload) continue;
            uint16_t tag;
            if (!outcome_row_tag(row, item, &tag)) fatal("invalid reported outcome tag");
            OutcomePayload payload = native_outcome_payload_layout(item.payload);
            printf("  %s(%s)   tag 0x%04X   %u payload bytes   alignment %u\n",
                   item.family == PANIC ? "panic" : "err", type_string(item.payload), tag, payload.bytes, payload.alignment);
        }
        return;
    }
    bool empty = i->result == VOID;
    size_t size = empty ? 0 : layout_size(i->result, false);
    size_t alignment = empty ? 1 : layout_size(i->result, true);
    printf("result %s   %s", f->name->text, type_string(i->result));
    bool optional = outcomes == NONE;
    size_t tag = optional ? 1 : 2;
    if (!optional && size > 16) {
        printf("   split   uint16 tag   success %zu bytes   alignment %zu\n", size, alignment);
        return;
    }
    size_t payload = size;
    if (!optional) {
        if (payload < sizeof(uint32_t)) payload = sizeof(uint32_t);
        if (alignment < sizeof(uint32_t)) alignment = sizeof(uint32_t);
    }
    size_t offset = round_to(tag, alignment);
    size_t bytes = round_to(offset + payload, alignment);
    dimensions(bytes, alignment, bytes - tag - payload, line);
    component("tag", optional ? "uint8" : "uint16", 0, tag, line);
    if (!empty) component("ok", type_string(i->result), offset, size, line);
    if (outcomes & NONE) printf("  none   tag %s\n", optional ? "1" : "0x4000");
    if (outcomes & ERROR) printf("  err   tag base 0x8000   offset %zu\n", offset);
    if (outcomes & PANIC) printf("  panic   tag base 0xc000   offset %zu\n", offset);
}

typedef struct {
    int link;
    Type type;
    Instruction *source;
    unsigned groups;
    bool inspected, ordered, removed, native;
} TableUse;

static TableUse *alias(TableUse *uses, int slot) {
    while (uses[slot].link != slot) {
        int parent = uses[slot].link;
        uses[slot].link = uses[parent].link;
        slot = parent;
    }
    return uses + slot;
}

static void connect_slots(TableUse *uses, int a, int b) {
    int x = alias(uses, a)->link;
    int y = alias(uses, b)->link;
    if (x < y) uses[y].link = x;
    if (x > y) uses[x].link = y;
}

static void observed(TableUse *uses, int first, int count) {
    for (int j = 0; j < count; ++j) alias(uses, first + j)->ordered = true;
}

static void inspect_tables(Program *p, Instance *i, TableUse *uses) {
    for (int j = 0; j < i->slots; ++j) uses[j].link = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (!op->inactive && (op->op == COPY || op->op == CLONE) && table_type((Type)op->imm))
            connect_slots(uses, op->dst, op->a);
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->inactive) continue;
        if (op->op == TABLE_NEW || op->op == TABLE_CLEAR || op->op == TABLE_PUT ||
            op->op == TABLE_UPDATE || op->op == TABLE_REPLACE) {
            TableUse *use = alias(uses, op->dst);
            if (!use->source) {
                use->source = op;
                use->type = (Type)op->imm;
                use->native = i->storage && native_table_home(i->storage[op->dst]);
            }
        }
        if (probes_table(op->op)) {
            bool writes = op->op == TABLE_PUT || op->op == TABLE_UPDATE;
            TableUse *use = alias(uses, writes ? op->dst : op->a);
            if (!op->narrow)
                use->groups |= table_group(p->cpu, op->profile, p->library, capped_vector(op->encoding));
            if (op->op == TABLE_GET || op->op == TABLE_REMOVE || op->op == TABLE_EQUAL) use->inspected = true;
            if (op->op == TABLE_REMOVE) use->removed = true;
        }
        switch (op->op) {
        case TABLE_STEP: case TABLE_COLLECT: case TABLE_UPDATE: case FORMAT: case PRINT: case DISPLAY:
            observed(uses, op->a, 1);
            break;
        case TABLE_COMBINE:
            observed(uses, op->a, 1);
            observed(uses, op->b, 1);
            break;
        case FINISH: case BORROW_VIEW:
            if (op->a) observed(uses, op->a, value_slots(op->imm));
            break;
        case INVOKE:
            observed(uses, op->a, op->callee->arguments);
            break;
        case TEXT_JOIN: case TEXT_FORMAT:
            observed(uses, op->a, op->imm & TEXT_PARTS);
            break;
        default: break;
        }
    }
}

static void table_summary(TableUse *use, bool advice) {
    Instruction *site = use->source;
    Type type = use->type;
    Type key = table_key(type), value = table_item(type);
    if (advice) {
        if (!use->inspected || use->ordered || (type & FLAT_TABLE)) return;
        printf("%s:%u   %s never uses insertion order here, consider %s\n",
               site->token->source->path, site->token->line, type_string(type), value ? "FlatDict" : "FlatSet");
        return;
    }
    printf("%s   %s:%u   %s %u bytes   alignment 8%s\n",
           type_string(type), site->token->source->path, site->token->line,
           use->native ? "native owner" : "descriptor", use->native ? 16u : SLOT_SIZE,
           use->native ? "   statically owned" : "");
    printf("  Swiss table   %s   load limit 7/8", type & FLAT_TABLE ? "flat" : "ordered");
    if (!use->groups) printf("   no probe");
    if (use->groups & 8) printf("   8 byte scalar groups");
    if (use->groups & 16) printf("   16 byte SSE2 groups");
    if (use->groups & 32) printf("   32 byte AVX2 groups");
    if (use->groups & 64) printf("   64 byte AVX512BW groups");
    printf("\n  control 1 byte   keys %u bytes", element_bytes(key));
    if (value) printf("   values %u bytes", element_bytes(value));
    if (!(type & FLAT_TABLE)) printf("   positions 4 bytes   deleted entries 1 bit");
    printf("\n  deleted markers %s", use->removed ? "input dependent" : "0%");
    if (site->op == TABLE_NEW) {
        uint32_t capacity = table_capacity(site->imm >> 32);
        TableStorage storage = table_storage(type, capacity);
        printf("   initial capacity %u   payload %zu bytes   heap block %zu bytes",
               capacity, storage.bytes, heap_block_bytes(storage.bytes));
    }
    putchar('\n');
}

static const char *column_name(Record *r, int j) {
    Token *name = r->fields[j].name;
    return name ? name->text : format(".%d", j);
}

static void row_summary(Instruction *op, size_t line, Storage home) {
    bool unique=unique_row_home(home);
    const RowLayout *layout = unique ? native_row_layout(home) : (const RowLayout *)row_bytes(op);
    Record *r = op->contract;
    printf("%s   %s:%u   %s %u bytes   alignment 8\n",
           type_string(r->type | LIST), op->token->source->path, op->token->line,
           unique ? "native statically owned row list" : "descriptor", unique ? 16 : SLOT_SIZE);
    if (!layout->block) printf("  soa   %u bytes per row   capacity multiple %u", layout->pitch, layout->quantum);
    else if (layout->block == 1) printf("  aos   stride %u", layout->pitch);
    else printf("  aosoa(%u)   block stride %u", layout->block, layout->pitch);
    printf("   storage prefix %u bytes\n", unique ? 0 : MANAGED_PREFIX);
    for (int j = 0; j < (int)layout->count; ++j) {
        const RowColumn *c = layout->columns + j;
        const char *name = r->tag_type ? j ? format("payload %d", j) : "tag" : column_name(r, j);
        const char *type = r->tag_type ? type_string(r->flat[j]) : field_type(r->fields[j]);
        printf("  %s %s   offset %u%s   stride %u", name, type,
               c->offset, layout->block ? "" : " * capacity", layout->block == 1 ? layout->pitch : c->width);
        if (layout->block) span(c->offset, (size_t)layout->block * c->width, line);
        putchar('\n');
    }
}

static void row_advice(Instruction *start) {
    Instruction *back = start->next;
    while (back && !((back->op == IF_COMPARE || back->op == JUMP) && back->target == start->target))
        back = back->next;
    if (!back || back->inactive || back->op != IF_COMPARE) return;
    Record *r = NULL;
    bool *seen = NULL;
    int fields = 0, slot = 0;
    for (Instruction *op = start->next; op != back; op = op->next) {
        if (op->inactive || op->b != back->a || (op->op != ROW_GET && op->op != ROW_SET)) continue;
        int base = op->op == ROW_GET ? op->a : op->dst;
        const RowLayout *layout = (const RowLayout *)op->text;
        int column = row_column(op);
        if (column < 0 || !layout || layout->block != 1) return;
        if (!r) {
            slot = base;
            r = op->contract;
            seen = allocate((size_t)r->count * sizeof(*seen));
        }
        if (base != slot || op->contract != r) return;
        if (!seen[column]) {
            seen[column] = true;
            if (++fields * 2 > r->count) return;
        }
    }
    if (!r) return;
    printf("%s:%u   %s loop uses only ", back->token->source->path, back->token->line, type_string(r->type | LIST));
    for (int j = 0; j < r->count; ++j)
        if (seen[j]) printf("%s%s", column_name(r, j), --fields ? ", " : "");
    printf(", consider soa or aosoa(simd)\n");
}

static void collection_layout(Program *p, Instance *i, bool advice) {
    bool tables = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->inactive) continue;
        if (!advice && (op->op == ROW_NEW || (op->op == ARRAY_STORAGE && op->contract)))
            row_summary(op, target_line(p), i->storage ? i->storage[op->dst] : (Storage){0});
        if (advice && op->op == LABEL && op->target->counted) row_advice(op);
        if (op->op >= TABLE_NEW && op->op <= TABLE_EQUAL) tables = true;
        if (advice || op->op != NEW_LIST) continue;
        Type list = instruction_type(op->imm);
        Storage home = i->storage ? i->storage[op->dst] : (Storage){0};
        unsigned header = home.header_list_home || home.list_home || home.slice_home ? 16 : SLOT_SIZE;
        unsigned cell = (native_nested_list_home(home) || native_nested_header_home(home)) ? 2u * (unsigned)sizeof(uintptr_t) :
                        home.header_list_home ? (unsigned)sizeof(uintptr_t) : element_bytes(element(list));
        printf("%s   %s:%u   %s %u bytes   alignment 8   stride %u%s\n",
               type_string(list), op->token->source->path, op->token->line,
               home.header_list_home || home.list_home || home.slice_home ? "native owner" : "legacy descriptor",
               header, cell, home.header_list_home || home.unique_owner ? "   statically owned" : "");
    }
    if (!tables) return;
    TableUse *uses = allocate((size_t)i->slots * sizeof(*uses));
    inspect_tables(p, i, uses);
    for (int j = 1; j < i->slots; ++j)
        if (uses[j].source) table_summary(uses + j, advice);
}

void layout_report(Program *p) {
    size_t line = target_line(p);
    printf("%s   %zu byte cache lines   spans from a line-aligned base\n", target_label(p), line);
    for (Module *m = p->modules; m; m = m->next)
        for (Record *r = m->records; r; r = r->next)
            if (!generic_record(r)) structure_layout(r, line);
    unsigned count;
    Record *const *all = record_types(&count);
    for (unsigned j = 0; j < count; ++j) {
        Record *r = all[j];
        if (r->application && r->application->variant) continue;
        if (r->open_tuple || (!r->tuple && !r->view_of && !(r->application && !r->application->open))) continue;
        value_slots(r->type);
        structure_layout(r, line);
    }
    for (Instance *i = p->instances; i; i = i->next) {
        result_layout(i, line);
        if (i->reachable) collection_layout(p, i, false);
    }
}

void layout_hints(Program *p) {
    for (Module *m = p->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            if (generic_record(r) || r->tag_type || !r->plain || r->reorder || r->base || r->count < 2) continue;
            int *order = allocate((size_t)r->count * sizeof(*order));
            size_t bytes = field_order(r, order);
            if (bytes >= r->bytes) continue;
            printf("%s   %zu bytes, %zu with field order ", r->name->text, r->bytes, bytes);
            for (int j = 0; j < r->count; ++j)
                printf("%s%s", j ? ", " : "", r->fields[order[j]].name->text);
            putchar('\n');
        }
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i->reachable) collection_layout(p, i, true);
}
