#include "risc_frame.h"
#include "risc_float.h"
#include "listing.h"
#include <unistd.h>

enum { PAYLOAD_WORDS = 5 };

typedef struct {
    Type type;
    int slot;
    unsigned part, width;
    uint32_t offset;
} RCell;

typedef struct {
    RCell *cells;
    size_t count;
    uint32_t bytes;
    unsigned words;
    bool registers;
} RPayload;

static RPayload payload_layout(Type type) {
    const OutcomeFields *fields = outcome_fields(type);
    RPayload out = {.cells = allocate(2 * fields->count * sizeof(RCell)), .bytes = fields->layout.bytes};
    for (size_t j = 0; j < fields->count; ++j) {
        OutcomeField leaf = fields->items[j];
        bool text = leaf.kind == OUTCOME_TEXT;
        unsigned width = leaf.type == VOID ? 0 : text ? OUTCOME_CELL : (unsigned)layout_size(leaf.type, false);
        out.cells[out.count++] = (RCell){leaf.type, leaf.slot, 0, width, leaf.offset};
        if (!text) continue;
        uint32_t at;
        if (!outcome_align(out.bytes, OUTCOME_CELL, &at) || at > INT32_MAX - OUTCOME_CELL)
            fatal("typed outcome layout overflow");
        out.cells[out.count++] = (RCell){leaf.type, leaf.slot, 1, OUTCOME_CELL, at};
        out.bytes = at + OUTCOME_CELL;
    }
    out.words = (out.bytes + 7) / 8;
    out.registers = out.words <= PAYLOAD_WORDS;
    return out;
}

void r_reserve_payload(Risc *e) {
    Program *p = e->program;
    uint32_t bytes = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        OutcomeRow row = native_outcome_row(i);
        for (size_t j = 0; j < row.count; ++j) {
            if (!row.items[j].payload) continue;
            RPayload payload = payload_layout(row.items[j].payload);
            if (!payload.registers && payload.bytes > bytes) bytes = payload.bytes;
        }
    }
    if (!bytes) return;
    if (p->global_bytes > INT32_MAX - 16 || bytes > INT32_MAX - 16 - p->global_bytes)
        error(p->main->function->name, "typed failure payload exceeds the native storage limit");
    e->payload_at = (p->global_bytes + 15) & ~15u;
    p->global_bytes = ((unsigned)e->payload_at + bytes + 7) & ~7u;
}

static uint16_t outcome_tag(RFunction *f, unsigned family, Type payload) {
    uint16_t tag;
    if (!f->instance->shared_outcomes ||
        !outcome_row_tag(*f->instance->shared_outcomes, (OutcomeAlternative){.payload = payload, .family = family}, &tag))
        fatal("typed outcome absent from the program row");
    return tag;
}

static bool single(RCell cell) {
    return cell.type != VOID && unqualified(cell.type) == F32;
}

static bool zero_extended(RCell cell) {
    return !integer(cell.type) || unsigned_type(cell.type);
}

static RRegister cell_bits(Risc *e, RFunction *f, int first, RCell cell, RRegister scratch) {
    RRegister value = r_read(e, f, first + cell.slot, cell.part, scratch);
    if (!single(cell)) return value;
    unsigned real = r_temporary_float(e, 0);
    r_to_float(e, real, value, true);
    r_float(e, RF_W_FROM_S, r_physical(e, scratch), real, 0, 0);
    return scratch;
}

static void pack(Risc *e, RFunction *f, int first, RPayload payload) {
    for (unsigned w = 0; w < payload.words; ++w) {
        RRegister out = (RRegister)(RR_T0 + w);
        bool empty = true;
        for (size_t j = 0; j < payload.count; ++j) {
            RCell cell = payload.cells[j];
            if (!cell.width || cell.offset / 8 != w) continue;
            unsigned shift = cell.offset % 8 * 8, bits = cell.width * 8;
            RRegister part = empty ? out : RR_T5, value = cell_bits(e, f, first, cell, part);
            if (shift + bits < 64) {
                r_extend(e, part, value, bits, true);
                value = part;
            }
            if (shift) {
                r_shift(e, LEFT, part, value, shift);
                value = part;
            }
            if (empty) r_move(e, out, value);
            else r_binary(e, BIT_OR, out, out, value);
            empty = false;
        }
        if (empty) r_move(e, out, RR_ZERO);
    }
    for (unsigned w = 0; w < payload.words; ++w) r_move(e, (RRegister)(RR_A0 + w), (RRegister)(RR_T0 + w));
}

void r_observe_payload(Risc *e, RFunction *f, Instruction *op) {
    e->recover = true;
    if (op->op == IF_REASON) return;
    const OutcomeFields *fields = outcome_fields(typed_outcome_payload(op));
    int first = op->op == FAIL ? op->a : op->dst;
    for (size_t j = 0; first && j < fields->count; ++j) {
        OutcomeField leaf = fields->items[j];
        if (leaf.kind == OUTCOME_LIST) r_unsupported(e, op->token, "a list in a failure");
        if (leaf.kind == OUTCOME_COUNT || (op->op == FAIL && leaf.type == VOID)) continue;
        RSlot *slot = f->slots + first + leaf.slot;
        ++slot->uses;
        if (op->op == FAIL) continue;
        if (slot->array_count || slot->span_type) fatal("typed failure overwrites a native scalar collection");
        slot->constant = false;
        slot->real = 0;
        slot->pair |= leaf.kind == OUTCOME_TEXT;
        slot->written = true;
    }
}

void r_fail(Risc *e, RFunction *f, Instruction *op) {
    Type type = typed_outcome_payload(op);
    RPayload payload = payload_layout(type);
    if (payload.registers) pack(e, f, op->a, payload);
    else {
        r_global(e, RR_T5, e->payload_at);
        for (size_t j = 0; j < payload.count; ++j) {
            RCell cell = payload.cells[j];
            if (cell.width)
                r_memory(e, false, cell.width, cell_bits(e, f, op->a, cell, RR_T4), RR_T5, cell.offset);
        }
    }
    unsigned family = typed_outcome_family(op);
    r_jump(e, r_typed_failure(e, op->token, outcome_tag(f, family, type)));
}

static RRegister unpack(Risc *e, RPayload payload, RCell cell, RRegister first) {
    RRegister value = RR_T0;
    if (!cell.width) return RR_ZERO;
    if (!payload.registers) {
        r_global(e, RR_T5, e->payload_at);
        r_memory(e, true, cell.width, value, RR_T5, cell.offset);
        if (!zero_extended(cell) && cell.width < 8) r_extend(e, value, value, cell.width * 8, false);
    } else if (cell.width == 8) value = (RRegister)(first + cell.offset / 8);
    else r_field(e, value, (RRegister)(first + cell.offset / 8), cell.offset % 8 * 8, cell.width * 8, zero_extended(cell));
    if (!single(cell)) return value;
    unsigned real = r_temporary_float(e, 0);
    r_float(e, RF_S_FROM_W, real, r_physical(e, value), 0, 0);
    r_from_float(e, value, real, true);
    return value;
}

void r_catch(Risc *e, RFunction *f, Instruction *op) {
    if (op->dst) {
        RPayload payload = payload_layout(typed_outcome_payload(op));
        for (size_t j = 0; j < payload.count; ++j) {
            RCell cell = payload.cells[j];
            r_write(e, f, op->dst + cell.slot, cell.part, unpack(e, payload, cell, RR_A0));
        }
    }
    r_success(e);
}

void r_test_outcome(Risc *e, RFunction *f, Instruction *op) {
    r_load(e, RR_T0, outcome_tag(f, typed_outcome_family(op), typed_outcome_payload(op)));
    r_branch(e, RC_EQ, RR_A6, RR_T0, op->target);
}

static void report_text(Risc *e, const char *text) {
    size_t at = e->data.size;
    r_message(e, STDERR_FILENO, text, strlen(text));
    list_data(e->program, at, e->data.size, "failure", NULL);
}

static void report_number(Risc *e, RRegister value, bool uns) {
    r_move(e, RR_A0, value);
    if (uns) r_move(e, RR_A1, RR_ZERO);
    else r_set(e, RC_LT, RR_A1, RR_A0, RR_ZERO);
    e->reports = true;
    r_call(e, &e->report_decimal);
}

static void report_cell(Risc *e, RPayload payload, FailureField field) {
    size_t at = 0;
    while (at < payload.count && (payload.cells[at].offset != field.offset || payload.cells[at].part)) ++at;
    if (at == payload.count) fatal("invalid root failure field");
    RCell cell = payload.cells[at];
    if (string(cell.type)) {
        r_move(e, RR_A2, unpack(e, payload, payload.cells[at + 1], RR_S0));
        r_move(e, RR_A1, unpack(e, payload, cell, RR_S0));
        r_load(e, RR_A0, STDERR_FILENO);
        if (wide_string(cell.type)) e->prints_wide = true;
        r_call(e, wide_string(cell.type) ? &e->wide_writer : &e->writer);
        return;
    }
    RRegister value = unpack(e, payload, cell, RR_S0);
    if (integer(cell.type)) report_number(e, value, unsigned_type(cell.type));
    else if (floating(cell.type)) {
        r_move(e, RR_A0, value);
        r_load(e, RR_A1, single(cell));
        e->reports_real = true;
        r_call(e, &e->report_real);
    } else {
        r_print_bool(e, value);
        r_load(e, RR_A0, STDERR_FILENO);
        r_call(e, &e->writer);
    }
}

void r_report_outcome(Risc *e, Label *done) {
    Instance *main = e->program->main;
    if (!typed_outcome_return(main)) return;
    OutcomeRow reached = outcome_result_row(main);
    enum { TAG = RR_S0 + PAYLOAD_WORDS, LINE };
    Label *builtin = r_label();
    r_load(e, RR_T0, OUTCOME_ERROR_TAG);
    r_branch(e, RC_BELOW, RR_A6, RR_T0, builtin);
    for (unsigned w = 0; w < PAYLOAD_WORDS; ++w) r_move(e, (RRegister)(RR_S0 + w), (RRegister)(RR_A0 + w));
    r_move(e, (RRegister)TAG, RR_A6);
    r_move(e, (RRegister)LINE, RR_A5);
    for (size_t j = 0; j < reached.count; ++j) {
        OutcomeAlternative item = reached.items[j];
        uint16_t tag;
        if (!item.payload) continue;
        if (!outcome_row_tag(native_outcome_row(main), item, &tag)) fatal("invalid root typed outcome tag");
        Label *next = r_label();
        r_load(e, RR_T0, tag);
        r_branch(e, RC_NE, (RRegister)TAG, RR_T0, next);
        report_text(e, item.family == PANIC ? "panic at line " : "err at line ");
        report_number(e, (RRegister)LINE, true);
        Buffer found = {0};
        failure_fields(&found, item.payload, 0, NULL);
        const FailureField *fields = (const FailureField *)(const void *)found.data;
        size_t count = found.size / sizeof(*fields);
        RPayload payload = payload_layout(item.payload);
        const char *text = format(count ? ": %s {" : ": %s\n", type_string(item.payload));
        for (size_t k = 0; k < count; ++k) {
            report_text(e, format("%s%s%s=", text, k ? ", " : "", fields[k].name));
            report_cell(e, payload, fields[k]);
            text = "";
        }
        report_text(e, count ? "}\n" : text);
        r_jump(e, done);
        r_bind(e, next);
    }
    r_bind(e, builtin);
}
