#include "risc_frame.h"
#include "listing.h"

RRegister r_length(Risc *e, RFunction *f, int slot, RRegister scratch) {
    return r_read(e, f, slot, 1, scratch);
}

static void bound(Risc *e, RRegister dst, bool relative, bool omitted, bool start) {
    if (omitted) {
        if (start) r_load(e, dst, 0);
        else r_step(e, dst, RR_T1, 0);
        return;
    }
    Label *end = r_label();
    if (relative) {
        r_binary(e, ADD, dst, dst, RR_T1);
        r_branch(e, RC_GE, dst, RR_ZERO, end);
        r_load(e, dst, 0);
    } else {
        r_branch(e, RC_LT, dst, RR_T1, end);
        r_step(e, dst, RR_T1, 0);
    }
    r_bind(e, end);
}

static void boundary(Risc *e, RRegister offset, bool wide, Label *invalid) {
    Label *valid = r_label();
    r_branch(e, RC_EQ, offset, RR_ZERO, valid);
    r_branch(e, RC_EQ, offset, RR_T1, valid);
    if (wide) {
        r_shift(e, LEFT, RR_T5, offset, 1);
        offset = RR_T5;
    }
    r_binary(e, ADD, RR_T5, RR_T0, offset);
    r_memory(e, true, wide ? 2 : 1, RR_T5, RR_T5, 0);
    r_shift(e, R_LSR, RR_T5, RR_T5, wide ? 10 : 6);
    r_step(e, RR_T5, RR_T5, wide ? -55 : -2);
    r_branch(e, RC_EQ, RR_T5, RR_ZERO, invalid);
    r_bind(e, valid);
}

static void view_data(Risc *e, RFunction *f, Instruction *op, unsigned width) {
    Label *empty = r_label(), *done = r_label();
    r_binary(e, SUB, RR_T3, RR_T3, RR_T2);
    r_branch(e, RC_GE, RR_ZERO, RR_T3, empty);
    if (width & (width - 1)) {
        r_load(e, RR_T4, width);
        r_binary(e, MUL, RR_T2, RR_T2, RR_T4);
    } else if (width > 1) r_shift(e, LEFT, RR_T2, RR_T2, (unsigned)__builtin_ctz(width));
    r_binary(e, ADD, RR_T0, RR_T0, RR_T2);
    r_jump(e, done);
    r_bind(e, empty);
    r_move(e, RR_T3, RR_ZERO);
    r_bind(e, done);
    if (f->slots[op->dst].heap_owned && string(instruction_type(op->imm))) {
        r_move(e, RR_A0, RR_T0);
        r_move(e, RR_A1, RR_T3);
        r_heap_take_copy(e, f, op, op->dst);
        return;
    }
    r_write(e, f, op->dst, 0, RR_T0);
    r_write(e, f, op->dst, 1, RR_T3);
}

void r_view(Risc *e, RFunction *f, Instruction *op) {
    unsigned flags = (unsigned)op->imm;
    Type type = instruction_type(flags);
    bool wide = wide_string(type), encoded = wide || unqualified(type) == UTF8;
    unsigned rows = f->slots[op->a].row_words;
    bool items = !rows && r_text_list_type(type) && f->slots[op->a].list_type;
    bool scalar = r_fixed_array_type(type) || rows || items;
    unsigned width = rows ? 8 * rows : items ? 16 : scalar ? element_bytes(element(type)) : wide ? 2 : 1;
    if (!(flags & OMIT_START)) {
        r_move(e, RR_T2, r_read(e, f, op->b, 0, RR_T2));
        if (!scalar || (op->reasons & (1u << P_INDEX)))
            r_branch(e, flags & RELATIVE ? RC_GE : RC_LT, RR_T2, RR_ZERO, r_failure(e, op->token, P_INDEX));
    }
    if (!(flags & OMIT_END)) {
        r_move(e, RR_T3, r_read(e, f, op->b + 1, 0, RR_T3));
        if (!scalar || (op->reasons & (1u << P_INDEX)))
            r_branch(e, flags & REL_END ? RC_GE : RC_LT, RR_T3, RR_ZERO, r_failure(e, op->token, P_INDEX));
    }
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    bound(e, RR_T2, flags & RELATIVE, flags & OMIT_START, true);
    bound(e, RR_T3, flags & REL_END, flags & OMIT_END, false);
    if (encoded) {
        Label *invalid = r_failure(e, op->token, E_ENCODING);
        boundary(e, RR_T2, wide, invalid);
        boundary(e, RR_T3, wide, invalid);
    }
    view_data(e, f, op, width);
}

static void saved(Risc *e, bool restore) {
    r_memory(e, restore, 8, RR_LR, RR_SP, 0);
    for (unsigned j = 0; j < 4; ++j)
        r_memory(e, restore, 8, (RRegister)(RR_S0 + j), RR_SP, 8 * (j + 1));
}

static void utf8_byte(Risc *e, unsigned shift, unsigned prefix) {
    r_shift(e, R_LSR, RR_T4, RR_T0, shift);
    if (prefix == 128) r_extend(e, RR_T4, RR_T4, 6, true);
    if (prefix) r_step(e, RR_T4, RR_T4, (int)prefix);
    r_memory(e, false, 1, RR_T4, RR_T1, 0);
    r_step(e, RR_T1, RR_T1, 1);
}

void r_wide_scalar(Risc *e, Label *invalid) {
    Label *single = r_label(), *two = r_label(), *three = r_label(), *pair = r_label();
    Label *last_two = r_label(), *last = r_label(), *done = r_label();
    r_memory(e, true, 2, RR_T0, RR_S2, 0);
    r_step(e, RR_S2, RR_S2, 2);
    r_step(e, RR_S3, RR_S3, -1);
    r_step(e, RR_T4, RR_T0, -128);
    r_branch(e, RC_LT, RR_T4, RR_ZERO, single);
    r_step(e, RR_T4, RR_T0, -2048);
    r_branch(e, RC_LT, RR_T4, RR_ZERO, two);
    r_shift(e, R_LSR, RR_T4, RR_T0, 10);
    r_step(e, RR_T4, RR_T4, -54);
    r_branch(e, RC_EQ, RR_T4, RR_ZERO, pair);
    r_step(e, RR_T4, RR_T4, -1);
    r_branch(e, RC_NE, RR_T4, RR_ZERO, three);
    r_jump(e, invalid);
    r_bind(e, pair);
    r_branch(e, RC_EQ, RR_S3, RR_ZERO, invalid);
    r_memory(e, true, 2, RR_T3, RR_S2, 0);
    r_shift(e, R_LSR, RR_T4, RR_T3, 10);
    r_step(e, RR_T4, RR_T4, -55);
    r_branch(e, RC_NE, RR_T4, RR_ZERO, invalid);
    r_step(e, RR_S2, RR_S2, 2);
    r_step(e, RR_S3, RR_S3, -1);
    r_extend(e, RR_T0, RR_T0, 10, true);
    r_shift(e, LEFT, RR_T0, RR_T0, 10);
    r_extend(e, RR_T3, RR_T3, 10, true);
    r_binary(e, BIT_OR, RR_T0, RR_T0, RR_T3);
    r_step(e, RR_T0, RR_T0, 65536);
    utf8_byte(e, 18, 240);
    utf8_byte(e, 12, 128);
    r_jump(e, last_two);
    r_bind(e, three);
    utf8_byte(e, 12, 224);
    r_bind(e, last_two);
    utf8_byte(e, 6, 128);
    r_jump(e, last);
    r_bind(e, two);
    utf8_byte(e, 6, 192);
    r_bind(e, last);
    utf8_byte(e, 0, 128);
    r_jump(e, done);
    r_bind(e, single);
    r_memory(e, false, 1, RR_T0, RR_T1, 0);
    r_step(e, RR_T1, RR_T1, 1);
    r_bind(e, done);
}

void r_wide_output(Risc *e) {
    Label *entry = &e->wide_writer;
    Label *chunk = r_label(), *loop = r_label(), *write = r_label(), *end = r_label(), *invalid = r_label();
    r_bind(e, entry);
    r_branch(e, RC_EQ, RR_A2, RR_ZERO, &e->writer);
    r_step(e, RR_SP, RR_SP, -R_TEXT_FRAME);
    saved(e, false);
    r_move(e, RR_S1, RR_A0);
    r_move(e, RR_S2, RR_A1);
    r_move(e, RR_S3, RR_A2);
    r_bind(e, chunk);
    r_move(e, RR_A0, RR_S1);
    r_step(e, RR_A1, RR_SP, R_TEXT_FRAME - 256);
    r_move(e, RR_T1, RR_A1);
    r_step(e, RR_T2, RR_A1, 253);
    r_bind(e, loop);
    r_wide_scalar(e, invalid);
    r_branch(e, RC_EQ, RR_S3, RR_ZERO, write);
    r_branch(e, RC_BELOW, RR_T1, RR_T2, loop);
    r_bind(e, write);
    r_binary(e, SUB, RR_A2, RR_T1, RR_A1);
    r_call(e, &e->writer);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, end);
    r_branch(e, RC_NE, RR_S3, RR_ZERO, chunk);
    r_jump(e, end);
    r_bind(e, invalid);
    r_load(e, RR_A0, 1);
    r_bind(e, end);
    saved(e, true);
    r_step(e, RR_SP, RR_SP, R_TEXT_FRAME);
    r_return(e);
    list_region(e->program, entry->position, e->code.size, "rt_output16");
}
