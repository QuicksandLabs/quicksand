#include "risc_frame.h"
#include "listing.h"

RRegister r_length(Risc *e, RFunction *f, int slot, RRegister scratch) {
    RRegister meta = r_read(e, f, slot, 1, scratch);
    if (!e->strided) return meta;
    r_extend(e, scratch, meta, 32, true);
    return scratch;
}

void r_stride(Risc *e, RFunction *f, int slot, RRegister dst) {
    if (!e->strided) {
        r_load(e, dst, 1);
        return;
    }
    RRegister meta = r_read(e, f, slot, 1, dst);
    r_shift(e, RIGHT, dst, meta, 32);
    r_step(e, dst, dst, 1);
}

static void bound(Risc *e, RRegister dst, bool reverse, bool relative, bool omitted, bool start) {
    if (omitted) {
        if (start == reverse) r_step(e, dst, RR_T1, reverse ? -1 : 0);
        else r_load(e, dst, reverse ? UINT64_MAX : 0);
        return;
    }
    Label *end = r_label();
    if (relative) {
        r_binary(e, ADD, dst, dst, RR_T1);
        r_branch(e, RC_GE, dst, RR_ZERO, end);
        r_load(e, dst, reverse ? UINT64_MAX : 0);
    } else {
        r_branch(e, RC_LT, dst, RR_T1, end);
        r_step(e, dst, RR_T1, reverse ? -1 : 0);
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
    } else if (e->strided) {
        r_binary(e, MUL, RR_T5, offset, RR_T4);
        offset = RR_T5;
    }
    r_binary(e, ADD, RR_T5, RR_T0, offset);
    r_memory(e, true, wide ? 2 : 1, RR_T5, RR_T5, 0);
    r_shift(e, R_LSR, RR_T5, RR_T5, wide ? 10 : 6);
    r_step(e, RR_T5, RR_T5, wide ? -55 : -2);
    r_branch(e, RC_EQ, RR_T5, RR_ZERO, invalid);
    r_bind(e, valid);
}

static void view_data(Risc *e, RFunction *f, Instruction *op, bool reverse, bool wide, bool one) {
    Label *empty = r_label(), *done = r_label();
    r_binary(e, SUB, RR_T3, reverse ? RR_T2 : RR_T3, reverse ? RR_T3 : RR_T2);
    r_branch(e, RC_GE, RR_ZERO, RR_T3, empty);
    if (!one) {
        if (reverse) r_binary(e, SUB, RR_T4, RR_ZERO, RR_T4);
        r_step(e, RR_T3, RR_T3, -1);
        r_binary(e, R_UDIV, RR_T3, RR_T3, RR_T4);
        r_step(e, RR_T3, RR_T3, 1);
    }
    if (wide) r_shift(e, LEFT, RR_T2, RR_T2, 1);
    else if (e->strided) {
        r_stride(e, f, op->a, RR_T5);
        r_binary(e, MUL, RR_T2, RR_T2, RR_T5);
    }
    r_binary(e, ADD, RR_T0, RR_T0, RR_T2);
    if (!wide && e->strided) {
        r_step(e, RR_T2, RR_T3, -1);
        r_branch(e, RC_EQ, RR_T2, RR_ZERO, done);
        if (!one) r_binary(e, MUL, RR_T5, RR_T5, RR_T4);
        if (reverse) r_binary(e, SUB, RR_T5, RR_ZERO, RR_T5);
        r_step(e, RR_T5, RR_T5, -1);
        r_shift(e, LEFT, RR_T5, RR_T5, 32);
        r_binary(e, BIT_OR, RR_T3, RR_T3, RR_T5);
    }
    r_jump(e, done);
    r_bind(e, empty);
    r_move(e, RR_T3, RR_ZERO);
    r_bind(e, done);
    r_write(e, f, op->dst, 0, RR_T0);
    r_write(e, f, op->dst, 1, RR_T3);
}

void r_view(Risc *e, RFunction *f, Instruction *op) {
    unsigned flags = (unsigned)op->imm;
    Type type = instruction_type(flags);
    bool wide = wide_string(type), encoded = wide || unqualified(type) == UTF8;
    bool reverse = flags & REL_STEP;
    RSlot step = f->slots[op->b + 2];
    bool one = step.constant && step.bits == 1;
    if (reverse && (encoded || one)) fatal("invalid reverse slice");
    if (!one) {
        r_move(e, RR_T4, r_read(e, f, op->b + 2, 0, RR_T4));
        Label *invalid = r_failure(e, op->token, P_STRIDE);
        if (encoded) {
            r_step(e, RR_T5, RR_T4, -1);
            r_branch(e, RC_NE, RR_T5, RR_ZERO, invalid);
        } else if (reverse) r_branch(e, RC_GE, RR_T4, RR_ZERO, invalid);
        else r_branch(e, RC_GE, RR_ZERO, RR_T4, invalid);
    }
    if (!(flags & OMIT_START)) {
        r_move(e, RR_T2, r_read(e, f, op->b, 0, RR_T2));
        r_branch(e, flags & RELATIVE ? RC_GE : RC_LT, RR_T2, RR_ZERO, r_failure(e, op->token, P_INDEX));
    }
    if (!(flags & OMIT_END)) {
        r_move(e, RR_T3, r_read(e, f, op->b + 1, 0, RR_T3));
        r_branch(e, flags & REL_END ? RC_GE : RC_LT, RR_T3, RR_ZERO, r_failure(e, op->token, P_INDEX));
    }
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    bound(e, RR_T2, reverse, flags & RELATIVE, flags & OMIT_START, true);
    bound(e, RR_T3, reverse, flags & REL_END, flags & OMIT_END, false);
    if (encoded) {
        Label *invalid = r_failure(e, op->token, E_ENCODING);
        if (e->strided && !wide) r_stride(e, f, op->a, RR_T4);
        boundary(e, RR_T2, wide, invalid);
        boundary(e, RR_T3, wide, invalid);
    }
    view_data(e, f, op, reverse, wide, one || encoded);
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

static void output_scalar(Risc *e, Label *invalid) {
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

void r_span_output(Risc *e, bool wide) {
    Label *entry = wide ? &e->wide_writer : &e->span_writer;
    Label *chunk = r_label(), *loop = r_label(), *write = r_label(), *end = r_label();
    Label *invalid = wide ? r_label() : NULL;
    r_bind(e, entry);
    if (!wide) {
        r_shift(e, RIGHT, RR_T0, RR_A2, 32);
        r_branch(e, RC_EQ, RR_T0, RR_ZERO, &e->writer);
        r_extend(e, RR_A2, RR_A2, 32, true);
    }
    r_branch(e, RC_EQ, RR_A2, RR_ZERO, &e->writer);
    r_step(e, RR_SP, RR_SP, -R_TEXT_FRAME);
    saved(e, false);
    if (!wide) r_step(e, RR_S0, RR_T0, 1);
    r_move(e, RR_S1, RR_A0);
    r_move(e, RR_S2, RR_A1);
    r_move(e, RR_S3, RR_A2);
    r_bind(e, chunk);
    r_move(e, RR_A0, RR_S1);
    r_step(e, RR_A1, RR_SP, R_TEXT_FRAME - 256);
    r_move(e, RR_T1, RR_A1);
    r_step(e, RR_T2, RR_A1, wide ? 253 : 256);
    r_bind(e, loop);
    if (wide) output_scalar(e, invalid);
    else {
        r_memory(e, true, 1, RR_T0, RR_S2, 0);
        r_memory(e, false, 1, RR_T0, RR_T1, 0);
        r_binary(e, ADD, RR_S2, RR_S2, RR_S0);
        r_step(e, RR_T1, RR_T1, 1);
        r_step(e, RR_S3, RR_S3, -1);
    }
    r_branch(e, RC_EQ, RR_S3, RR_ZERO, write);
    r_branch(e, RC_BELOW, RR_T1, RR_T2, loop);
    r_bind(e, write);
    r_binary(e, SUB, RR_A2, RR_T1, RR_A1);
    r_call(e, &e->writer);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, end);
    r_branch(e, RC_NE, RR_S3, RR_ZERO, chunk);
    if (wide) {
        r_jump(e, end);
        r_bind(e, invalid);
        r_load(e, RR_A0, 1);
    }
    r_bind(e, end);
    saved(e, true);
    r_step(e, RR_SP, RR_SP, R_TEXT_FRAME);
    r_return(e);
    list_region(e->program, entry->position, e->code.size, wide ? "rt_output16" : "rt_output_view");
}
