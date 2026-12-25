#include "risc_frame.h"
#include "risc_float.h"
#include "listing.h"
#include "unit.h"
#include "risc_outcome_layout.h"
#include "heap_layout.h"

typedef struct {
    Type type;
    int slot;
    unsigned offset, bytes;
    const char *name;
} ROutcomeCell;

typedef struct {
    Buffer cells;
    unsigned bytes;
} ROutcome;

static void outcome_cells(Buffer *cells, Type type, int slot, unsigned pos, const char *name, bool hidden) {
    hidden |= (type & TAINT) != 0;
    if (string(type)) {
        ROutcomeCell cell = {.type = type, .slot = slot, .offset = pos, .bytes = TEXT_PREFIX,
                             .name = hidden ? NULL : name};
        append(cells, &cell, sizeof(cell));
        return;
    }
    Type scalar = unit_storage(type);
    if (integer(scalar) || floating(scalar) || unqualified(scalar) == BOOL) {
        ROutcomeCell cell = {.type = scalar, .slot = slot, .offset = pos,
                             .bytes = (unsigned)layout_size(scalar, false), .name = hidden ? NULL : name};
        append(cells, &cell, sizeof(cell));
        return;
    }
    Record *r = record(type);
    if (!r) fatal("invalid RISC outcome payload");
    if (!r->count) {
        ROutcomeCell cell = {.type = VOID, .slot = slot, .offset = pos};
        append(cells, &cell, sizeof(cell));
        return;
    }
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        const char *part = field.name ? field.name->text : format("out%d", j);
        outcome_cells(cells, field.type, slot + field.offset, pos + native_outcome_field_offset(type, j),
                      name ? format("%s.%s", name, part) : part, hidden || (field.name && private_name(field.name)));
    }
}

static ROutcome outcome_layout_risc(Type type) {
    ROutcome out = {.bytes = native_outcome_payload_layout(type).bytes};
    outcome_cells(&out.cells, type, 0, 0, NULL, false);
    return out;
}

static bool wide_payload(Type type) {
    return type && native_outcome_payload_layout(type).bytes > RISC_OUTCOME_WORDS * 8;
}

static OutcomeRow result_row(Instance *i) {
    return i->outcome_result.count ? i->outcome_result : i->function->outcome_row;
}

unsigned r_outcome_wide_bytes(OutcomeRow row) {
    unsigned bytes = 0;
    for (size_t j = 0; j < row.count; ++j)
        if (wide_payload(row.items[j].payload)) {
            unsigned size = native_outcome_payload_layout(row.items[j].payload).bytes;
            if (size > bytes) bytes = size;
        }
    return bytes;
}

static uint16_t outcome_tag(Risc *e, unsigned family, Type type) {
    uint16_t tag;
    if (!outcome_row_tag(e->outcomes, (OutcomeAlternative){.family = family, .payload = type}, &tag))
        fatal("typed outcome absent from the RISC program row");
    return tag;
}

void r_prepare_outcomes(Risc *e) {
    for (Instance *i = e->program->instances; i; i = i->next) {
        if (!i->retained) continue;
        OutcomeRow rows[] = {native_body(i)->outcome_active, result_row(i), i->function->outcome_row};
        for (size_t k = 0; k < sizeof(rows) / sizeof(*rows); ++k)
            for (size_t j = 0; j < rows[k].count; ++j) {
                OutcomeAlternative item = rows[k].items[j];
                if (!item.payload) continue;
                if (!risc_outcome_payload_supported(item.payload))
                    r_unsupported(e, i->function->name, "this managed typed failure payload");
                e->text_outcomes |= managed_outcome_payload(item.payload);
                if (native_outcome_payload_layout(item.payload).bytes > MAX_STACK - 16)
                    error(i->function->name, "typed failure payload exceeds the native stack limit");
                uint16_t tag;
                if (outcome_row_tag(e->outcomes, item, &tag)) continue;
                if (outcome_row_family_count(e->outcomes, item.family) >= OUTCOME_LIMIT)
                    fatal("typed outcome row exceeds its tag range");
                OutcomeAlternative *items = allocate((e->outcomes.count + 1) * sizeof(*items));
                if (e->outcomes.count) __builtin_memcpy(items, e->outcomes.items, e->outcomes.count * sizeof(*items));
                items[e->outcomes.count] = item;
                e->outcomes = (OutcomeRow){items, e->outcomes.count + 1};
            }
    }
    e->recover |= e->outcomes.count != 0;
}

void r_observe_outcome(Risc *e, RFunction *f, Instruction *op) {
    Type type = typed_outcome_payload(op);
    ROutcome out = outcome_layout_risc(type);
    e->recover = true;
    if (op->op != FAIL) f->calls = f->handlers = true;
    if (out.bytes > RISC_OUTCOME_WORDS * 8 && out.bytes > f->outcome_bytes) f->outcome_bytes = out.bytes;
    if (op->op == IF_REASON) return;
    if (op->op == CATCH && op->dst && wide_payload(type)) f->outcome_catches = true;
    int first = op->op == FAIL ? op->a : op->dst;
    const ROutcomeCell *cells = (const ROutcomeCell *)(const void *)out.cells.data;
    for (size_t j = 0; first && j < out.cells.size / sizeof(*cells); ++j) {
        if (op->op == FAIL && !cells[j].bytes) continue;
        RSlot *slot = f->slots + first + cells[j].slot;
        ++slot->uses;
        if (op->op == FAIL) {
            if (string(cells[j].type) && !r_outcome_header_proven(f, first + cells[j].slot))
                r_unsupported(e, op->token, "typed string outcome without a proven static whole header");
            continue;
        }
        bool text = string(cells[j].type);
        if (slot->array_count || slot->span_type || (slot->pair && !text))
            fatal("typed outcome overwrites incompatible native storage");
        slot->constant = false;
        slot->written = true;
        if (text) slot->static_text = slot->pair = true;
    }
}

static RRegister payload_bits(Risc *e, RFunction *f, int first, ROutcomeCell cell, RRegister scratch) {
    RRegister value = r_read(e, f, first + cell.slot, 0, scratch);
    if (string(cell.type)) {
        r_step(e, scratch, value, -TEXT_PREFIX);
        return scratch;
    }
    if (unqualified(cell.type) != F32) return value;
    unsigned real = r_temporary_float(e, 0);
    r_to_float(e, real, value, true);
    r_float(e, RF_W_FROM_S, r_physical(e, scratch), real, 0, 0);
    return scratch;
}

static void pack_words(Risc *e, RFunction *f, int first, ROutcome out) {
    const ROutcomeCell *cells = (const ROutcomeCell *)(const void *)out.cells.data;
    unsigned words = (out.bytes + 7) / 8;
    for (unsigned w = 0; w < words; ++w) {
        RRegister word = (RRegister)(RR_T0 + w);
        r_move(e, word, RR_ZERO);
        for (size_t j = 0; j < out.cells.size / sizeof(*cells); ++j) {
            ROutcomeCell cell = cells[j];
            RiscOutcomePart part = risc_outcome_word_part(cell.offset, cell.bytes, w);
            if (!part.bytes) continue;
            RRegister value = payload_bits(e, f, first, cell, RR_T5);
            if (part.source) {
                r_shift(e, R_LSR, RR_T5, value, 8 * part.source);
                value = RR_T5;
            }
            if (part.bytes < 8) {
                r_extend(e, RR_T5, value, 8 * part.bytes, true);
                value = RR_T5;
            }
            if (part.target) {
                r_shift(e, LEFT, RR_T5, value, 8 * part.target);
                value = RR_T5;
            }
            r_binary(e, BIT_OR, word, word, value);
        }
    }
    for (unsigned w = 0; w < words; ++w)
        r_move(e, (RRegister)(RR_A0 + w), (RRegister)(RR_T0 + w));
}

static void store_cell(Risc *e, RRegister base, unsigned offset, unsigned bytes, RRegister bits) {
    for (unsigned used = 0; used < bytes;) {
        unsigned piece = risc_outcome_memory_piece(offset + used, bytes - used);
        RRegister value = bits;
        if (used) {
            r_shift(e, R_LSR, RR_T3, bits, 8 * used);
            value = RR_T3;
        }
        r_memory(e, false, piece, value, base, offset + used);
        used += piece;
    }
}

static RRegister load_cell(Risc *e, RRegister base, unsigned offset, unsigned bytes) {
    r_move(e, RR_T0, RR_ZERO);
    for (unsigned used = 0; used < bytes;) {
        unsigned piece = risc_outcome_memory_piece(offset + used, bytes - used);
        r_memory(e, true, piece, RR_T1, base, offset + used);
        if (used) r_shift(e, LEFT, RR_T1, RR_T1, 8 * used);
        r_binary(e, BIT_OR, RR_T0, RR_T0, RR_T1);
        used += piece;
    }
    return RR_T0;
}

void r_outcome_address(Risc *e, RFunction *f, RRegister dst) {
    if (f->outcome_forward) r_memory(e, true, 8, dst, RR_SP, f->outcome_return_at);
    else r_step(e, dst, RR_SP, (int)f->outcome_at);
}

static void pack_memory(Risc *e, RFunction *f, int first, ROutcome out) {
    if (out.bytes > f->outcome_bytes) fatal("unplanned native outcome frame");
    r_outcome_address(e, f, RR_T2);
    const ROutcomeCell *cells = (const ROutcomeCell *)(const void *)out.cells.data;
    for (size_t j = 0; j < out.cells.size / sizeof(*cells); ++j) {
        ROutcomeCell cell = cells[j];
        if (!cell.bytes) continue;
        store_cell(e, RR_T2, cell.offset, cell.bytes, payload_bits(e, f, first, cell, RR_T4));
    }
}

void r_fail_outcome(Risc *e, RFunction *f, Instruction *op) {
    Type type = typed_outcome_payload(op);
    ROutcome out = outcome_layout_risc(type);
    if (wide_payload(type)) pack_memory(e, f, op->a, out);
    else pack_words(e, f, op->a, out);
    unsigned family = typed_outcome_family(op);
    r_load(e, RR_A5, op->token->line);
    r_load(e, RR_A6, outcome_tag(e, family, type));
    r_load(e, RR_A7, family);
    r_jump(e, e->landing);
}

static RRegister unpack_cell(Risc *e, ROutcomeCell cell, bool wide, RRegister base, RRegister first) {
    if (!cell.bytes) return RR_ZERO;
    RRegister value;
    if (wide) value = load_cell(e, base, cell.offset, cell.bytes);
    else {
        unsigned shift = (cell.offset % 8) * 8;
        RRegister word = (RRegister)(first + cell.offset / 8);
        if (shift) r_shift(e, R_LSR, RR_T0, word, shift);
        else r_move(e, RR_T0, word);
        if (shift + cell.bytes * 8 > 64) {
            r_shift(e, LEFT, RR_T1, (RRegister)(word + 1), 64 - shift);
            r_binary(e, BIT_OR, RR_T0, RR_T0, RR_T1);
        }
        value = RR_T0;
    }
    if (cell.bytes < 8) {
        r_extend(e, RR_T0, value, cell.bytes * 8, !integer(cell.type) || unsigned_type(cell.type));
        value = RR_T0;
    }
    if (unqualified(cell.type) == F32) {
        unsigned real = r_temporary_float(e, 0);
        r_float(e, RF_S_FROM_W, real, r_physical(e, value), 0, 0);
        r_from_float(e, RR_T0, real, true);
        value = RR_T0;
    }
    return value;
}

void r_catch_outcome(Risc *e, RFunction *f, Instruction *op) {
    Type type = typed_outcome_payload(op);
    if (op->dst) {
        ROutcome out = outcome_layout_risc(type);
        bool wide = wide_payload(type);
        if (wide) r_outcome_address(e, f, RR_T2);
        const ROutcomeCell *cells = (const ROutcomeCell *)(const void *)out.cells.data;
        for (size_t j = 0; j < out.cells.size / sizeof(*cells); ++j) {
            ROutcomeCell cell = cells[j];
            RRegister value = unpack_cell(e, cell, wide, RR_T2, RR_A0);
            if (string(cell.type)) {
                r_memory(e, true, 8, RR_T1, value, 0);
                r_step(e, RR_T0, value, TEXT_PREFIX);
                r_write(e, f, op->dst + cell.slot, 0, RR_T0);
                r_write(e, f, op->dst + cell.slot, 1, RR_T1);
            } else r_write(e, f, op->dst + cell.slot, 0, value);
        }
    }
    r_success(e);
}

void r_test_outcome(Risc *e, Instruction *op) {
    r_load(e, RR_T0, outcome_tag(e, typed_outcome_family(op), typed_outcome_payload(op)));
    r_branch(e, RC_EQ, RR_A6, RR_T0, op->target);
}

void r_return_outcome(Risc *e, RFunction *f) {
    if (!f->outcome_return_bytes || f->outcome_forward) return;
    OutcomeRow row = result_row(f->instance);
    Label *done = r_label();
    for (size_t j = 0; j < row.count; ++j) {
        OutcomeAlternative item = row.items[j];
        if (!wide_payload(item.payload)) continue;
        Label *next = r_label();
        r_load(e, RR_T0, outcome_tag(e, item.family, item.payload));
        r_branch(e, RC_NE, RR_A6, RR_T0, next);
        r_memory(e, true, 8, RR_T4, RR_SP, f->outcome_return_at);
        r_outcome_address(e, f, RR_T2);
        ROutcome out = outcome_layout_risc(item.payload);
        const ROutcomeCell *cells = (const ROutcomeCell *)(const void *)out.cells.data;
        for (size_t k = 0; k < out.cells.size / sizeof(*cells); ++k) {
            ROutcomeCell cell = cells[k];
            if (!cell.bytes) continue;
            RRegister value = load_cell(e, RR_T2, cell.offset, cell.bytes);
            store_cell(e, RR_T4, cell.offset, cell.bytes, value);
        }
        r_jump(e, done);
        r_bind(e, next);
    }
    r_bind(e, done);
}

static void report_text(Risc *e, const char *text) {
    size_t at = e->data.size, length = strlen(text);
    append(&e->data, text, length);
    r_load(e, RR_A0, 2);
    r_address(e, RR_A1, at);
    r_load(e, RR_A2, length);
    r_call(e, &e->writer);
    list_data(e->program, at, e->data.size, "failure", NULL);
}

static void report_number(Risc *e, RRegister value, bool uns) {
    r_move(e, RR_A0, value);
    if (uns) r_move(e, RR_A1, RR_ZERO);
    else r_set(e, RC_LT, RR_A1, RR_A0, RR_ZERO);
    e->reports = true;
    r_call(e, &e->report_decimal);
}

static void report_cell(Risc *e, ROutcomeCell cell, bool wide) {
    RRegister value = unpack_cell(e, cell, wide, RR_SP, RR_S0);
    if (string(cell.type)) {
        r_memory(e, true, 8, RR_A2, value, 0);
        r_step(e, RR_A1, value, TEXT_PREFIX);
        r_load(e, RR_A0, 2);
        if (wide_string(cell.type)) e->prints_wide = true;
        r_call(e, wide_string(cell.type) ? &e->wide_writer : &e->writer);
    } else if (integer(cell.type)) report_number(e, value, unsigned_type(cell.type));
    else if (floating(cell.type)) {
        r_move(e, RR_A0, value);
        r_load(e, RR_A1, unqualified(cell.type) == F32);
        e->reports_real = true;
        r_call(e, &e->report_real);
    } else {
        Label *no = r_label(), *done = r_label();
        r_branch(e, RC_EQ, value, RR_ZERO, no);
        report_text(e, "true");
        r_jump(e, done);
        r_bind(e, no);
        report_text(e, "false");
        r_bind(e, done);
    }
}

void r_report_outcome(Risc *e) {
    OutcomeRow row = result_row(e->program->main);
    if (!typed_outcome_row(row)) return;
    Label *legacy = r_label();
    r_load(e, RR_T0, OUTCOME_ERROR_TAG);
    r_branch(e, RC_BELOW, RR_A6, RR_T0, legacy);
    for (unsigned w = 0; w < RISC_OUTCOME_WORDS; ++w)
        r_move(e, (RRegister)(RR_S0 + w), (RRegister)(RR_A0 + w));
    r_move(e, RR_S5, RR_A6);
    r_move(e, RR_S6, RR_A5);
    for (size_t j = 0; j < row.count; ++j) {
        OutcomeAlternative item = row.items[j];
        if (!item.payload) continue;
        Label *next = r_label();
        r_load(e, RR_T0, outcome_tag(e, item.family, item.payload));
        r_branch(e, RC_NE, RR_S5, RR_T0, next);
        report_text(e, item.family == PANIC ? "panic at line " : "err at line ");
        report_number(e, RR_S6, true);
        report_text(e, format(": %s", type_string(item.payload)));
        ROutcome out = outcome_layout_risc(item.payload);
        const ROutcomeCell *cells = (const ROutcomeCell *)(const void *)out.cells.data;
        bool shown = false;
        for (size_t k = 0; k < out.cells.size / sizeof(*cells); ++k) {
            if (!cells[k].name) continue;
            report_text(e, format("%s%s=", shown ? ", " : " {", cells[k].name));
            shown = true;
            report_cell(e, cells[k], wide_payload(item.payload));
        }
        report_text(e, shown ? "}\n" : "\n");
        r_load(e, RR_A0, 1);
        r_jump(e, &e->exit);
        r_bind(e, next);
    }
    report_text(e, "qs: invalid native outcome tag\n");
    r_load(e, RR_A0, 1);
    r_jump(e, &e->exit);
    r_bind(e, legacy);
}
