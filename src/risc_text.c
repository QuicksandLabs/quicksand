#include "risc_frame.h"
#include "unicode_space.h"

static void step(Risc *e, RFunction *f, int slot, unsigned width, RRegister p) {
    if (e->strided && width == 1) {
        r_stride(e, f, slot, RR_T4);
        r_binary(e, ADD, p, p, RR_T4);
    } else r_step(e, p, p, (int)width);
}

static void membership(Risc *e, RFunction *f, Instruction *op, unsigned width) {
    Label *loop = r_label(), *found = r_label(), *done = r_label();
    bool invert = (op->imm >> 16) & 1;
    r_move(e, RR_T0, r_read(e, f, op->b, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->b, RR_T1));
    RRegister needle = r_read(e, f, op->a, 0, RR_T2);
    r_load(e, RR_T3, invert);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_bind(e, loop);
    r_memory(e, true, width, RR_T4, RR_T0, 0);
    r_branch(e, RC_EQ, RR_T4, needle, found);
    step(e, f, op->b, width, RR_T0);
    r_step(e, RR_T1, RR_T1, -1);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    r_jump(e, done);
    r_bind(e, found);
    r_load(e, RR_T3, !invert);
    r_bind(e, done);
    if (op->op == IF_COMPARE) r_branch(e, RC_NE, RR_T3, RR_ZERO, op->target);
    else r_write(e, f, op->dst, 0, RR_T3);
}

static void compare(Risc *e, RFunction *f, Instruction *op, Operator kind, unsigned width) {
    Label *loop = r_label(), *mismatch = r_label(), *done = r_label();
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    r_move(e, RR_T2, r_read(e, f, op->b, 0, RR_T2));
    r_move(e, RR_T3, r_length(e, f, op->b, RR_T3));
    if (op->op == STRING_OP) {
        r_branch(e, RC_BELOW, RR_T1, RR_T3, done);
        if ((op->imm & 255) == ENDS) {
            r_binary(e, SUB, RR_T1, RR_T1, RR_T3);
            if (width == 2) r_shift(e, LEFT, RR_T1, RR_T1, 1);
            else if (e->strided) {
                r_stride(e, f, op->a, RR_T4);
                r_binary(e, MUL, RR_T1, RR_T1, RR_T4);
            }
            r_binary(e, ADD, RR_T0, RR_T0, RR_T1);
        }
        r_move(e, RR_T1, RR_T3);
    } else if (kind == EQ || kind == NE) r_branch(e, RC_NE, RR_T1, RR_T3, done);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    if (kind != EQ && kind != NE) r_branch(e, RC_EQ, RR_T3, RR_ZERO, done);
    r_memory(e, true, width, RR_T4, RR_T0, 0);
    r_memory(e, true, width, RR_T5, RR_T2, 0);
    r_branch(e, RC_NE, RR_T4, RR_T5, mismatch);
    step(e, f, op->a, width, RR_T0);
    step(e, f, op->b, width, RR_T2);
    r_step(e, RR_T1, RR_T1, -1);
    r_step(e, RR_T3, RR_T3, -1);
    r_jump(e, loop);
    r_bind(e, mismatch);
    r_move(e, RR_T1, RR_T4);
    r_move(e, RR_T3, RR_T5);
    r_bind(e, done);
    bool reverse = kind == GT || kind == LE;
    RRegister lhs = reverse ? RR_T3 : RR_T1, rhs = reverse ? RR_T1 : RR_T3;
    RCondition test = kind == EQ ? RC_EQ : kind == NE ? RC_NE :
                      kind == LT || kind == GT ? RC_BELOW : RC_AT_LEAST;
    if (op->op == IF_COMPARE) r_branch(e, test, lhs, rhs, op->target);
    else {
        r_set(e, test, RR_T2, lhs, rhs);
        r_write(e, f, op->dst, 0, RR_T2);
    }
}

void r_text_compare(Risc *e, RFunction *f, Instruction *op) {
    Operator kind = (Operator)((op->imm >> 8) & 255);
    unsigned width = (unsigned)text_width(op->imm & 255);
    if (kind == CONTAINS) membership(e, f, op, width);
    else if (kind >= EQ && kind <= GE) compare(e, f, op, kind, width);
    else r_unsupported(e, op->token, "this text comparison");
}

static void trim(Risc *e, unsigned width, bool left) {
    Label *loop = r_label(), *done = r_label(), *space = r_label();
    if (!left) {
        r_binary(e, MUL, RR_T3, RR_T1, RR_T2);
        r_binary(e, ADD, RR_T3, RR_T3, RR_T0);
    }
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    if (!left) r_binary(e, SUB, RR_T3, RR_T3, RR_T2);
    r_memory(e, true, width, RR_T4, left ? RR_T0 : RR_T3, 0);
    r_step(e, RR_T5, RR_T4, -32);
    r_branch(e, RC_EQ, RR_T5, RR_ZERO, space);
    r_step(e, RR_T5, RR_T4, -9);
    r_branch(e, RC_LT, RR_T5, RR_ZERO, done);
    r_step(e, RR_T5, RR_T4, -14);
    r_branch(e, RC_GE, RR_T5, RR_ZERO, done);
    r_bind(e, space);
    if (left) r_binary(e, ADD, RR_T0, RR_T0, RR_T2);
    r_step(e, RR_T1, RR_T1, -1);
    r_jump(e, loop);
    r_bind(e, done);
}

static void trim_bytes(Risc *e, bool left) {
    Label *loop = r_label(), *scan = r_label(), *match = r_label(), *done = r_label();
    if (!left) {
        r_binary(e, MUL, RR_T3, RR_T1, RR_T2);
        r_binary(e, ADD, RR_T3, RR_T3, RR_T0);
    }
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    if (!left) r_binary(e, SUB, RR_T3, RR_T3, RR_T2);
    r_memory(e, true, 1, RR_T4, left ? RR_T0 : RR_T3, 0);
    r_move(e, RR_A3, RR_A0);
    r_move(e, RR_A4, RR_A1);
    r_bind(e, scan);
    r_branch(e, RC_EQ, RR_A4, RR_ZERO, done);
    r_memory(e, true, 1, RR_T5, RR_A3, 0);
    r_branch(e, RC_EQ, RR_T5, RR_T4, match);
    r_binary(e, ADD, RR_A3, RR_A3, RR_A2);
    r_step(e, RR_A4, RR_A4, -1);
    r_jump(e, scan);
    r_bind(e, match);
    if (left) r_binary(e, ADD, RR_T0, RR_T0, RR_T2);
    r_step(e, RR_T1, RR_T1, -1);
    r_jump(e, loop);
    r_bind(e, done);
}

static void scalar_at(Risc *e, unsigned width, bool left, RRegister count, Label *done) {
    Label *ready = r_label();
    if (left) r_move(e, RR_T3, RR_T0);
    else {
        r_step(e, RR_T3, RR_T1, -1);
        if (width == 2) r_shift(e, LEFT, RR_T3, RR_T3, 1);
        r_binary(e, ADD, RR_T3, RR_T0, RR_T3);
    }
    r_load(e, count, 1);
    r_memory(e, true, width, RR_T4, RR_T3, 0);
    if (width == 2) {
        r_shift(e, R_LSR, RR_T4, RR_T4, 10);
        r_step(e, RR_T4, RR_T4, left ? -54 : -55);
        r_branch(e, RC_NE, RR_T4, RR_ZERO, ready);
        r_load(e, count, 2);
        r_branch(e, RC_BELOW, RR_T1, count, done);
        if (!left) r_step(e, RR_T3, RR_T3, -2);
    } else if (left) {
        r_step(e, RR_T5, RR_T4, -128);
        r_branch(e, RC_LT, RR_T5, RR_ZERO, ready);
        r_load(e, count, 2);
        r_step(e, RR_T5, RR_T4, -224);
        r_branch(e, RC_LT, RR_T5, RR_ZERO, ready);
        r_load(e, count, 3);
        r_step(e, RR_T5, RR_T4, -240);
        r_branch(e, RC_LT, RR_T5, RR_ZERO, ready);
        r_load(e, count, 4);
    } else {
        Label *lead = r_label();
        r_bind(e, lead);
        r_shift(e, R_LSR, RR_T4, RR_T4, 6);
        r_step(e, RR_T4, RR_T4, -2);
        r_branch(e, RC_NE, RR_T4, RR_ZERO, ready);
        r_branch(e, RC_EQ, count, RR_T1, done);
        r_step(e, RR_T5, count, -4);
        r_branch(e, RC_EQ, RR_T5, RR_ZERO, done);
        r_step(e, RR_T3, RR_T3, -1);
        r_step(e, count, count, 1);
        r_memory(e, true, 1, RR_T4, RR_T3, 0);
        r_jump(e, lead);
    }
    r_bind(e, ready);
    r_branch(e, RC_BELOW, RR_T1, count, done);
}

static void trim_scalars(Risc *e, unsigned width, bool left) {
    Label *loop = r_label(), *scan = r_label(), *units = r_label(), *different = r_label(), *done = r_label();
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, done);
    scalar_at(e, width, left, RR_A5, done);
    r_move(e, RR_A3, RR_A0);
    r_move(e, RR_A4, RR_A1);
    r_bind(e, scan);
    r_branch(e, RC_BELOW, RR_A4, RR_A5, done);
    r_move(e, RR_A2, RR_ZERO);
    r_bind(e, units);
    if (width == 2) r_shift(e, LEFT, RR_T4, RR_A2, 1);
    else r_move(e, RR_T4, RR_A2);
    r_binary(e, ADD, RR_T5, RR_T4, RR_A3);
    r_binary(e, ADD, RR_T4, RR_T4, RR_T3);
    r_memory(e, true, width, RR_T5, RR_T5, 0);
    r_memory(e, true, width, RR_T4, RR_T4, 0);
    r_branch(e, RC_NE, RR_T4, RR_T5, different);
    r_step(e, RR_A2, RR_A2, 1);
    r_branch(e, RC_BELOW, RR_A2, RR_A5, units);
    if (left) {
        if (width == 2) r_shift(e, LEFT, RR_T4, RR_A5, 1);
        else r_move(e, RR_T4, RR_A5);
        r_binary(e, ADD, RR_T0, RR_T0, RR_T4);
    }
    r_binary(e, SUB, RR_T1, RR_T1, RR_A5);
    r_jump(e, loop);
    r_bind(e, different);
    r_step(e, RR_A3, RR_A3, (int)width);
    r_step(e, RR_A4, RR_A4, -1);
    r_jump(e, scan);
    r_bind(e, done);
}

static void trim_unicode(Risc *e, unsigned width, bool left) {
    Label *loop = r_label(), *space = r_label(), *done = r_label();
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    if (width == 2) {
        if (left) r_move(e, RR_T3, RR_T0);
        else {
            r_step(e, RR_T3, RR_T1, -1);
            r_shift(e, LEFT, RR_T3, RR_T3, 1);
            r_binary(e, ADD, RR_T3, RR_T0, RR_T3);
        }
        r_memory(e, true, 2, RR_T4, RR_T3, 0);
    } else {
        Label *decoded = r_label(), *three = r_label(), *tail = r_label();
        scalar_at(e, 1, left, RR_T2, done);
        r_memory(e, true, 1, RR_T4, RR_T3, 0);
        r_step(e, RR_T5, RR_T2, -1);
        r_branch(e, RC_EQ, RR_T5, RR_ZERO, decoded);
        r_step(e, RR_T5, RR_T2, -3);
        r_branch(e, RC_LT, RR_ZERO, RR_T5, done);
        r_branch(e, RC_EQ, RR_T5, RR_ZERO, three);
        r_extend(e, RR_T4, RR_T4, 5, true);
        r_jump(e, tail);
        r_bind(e, three);
        r_extend(e, RR_T4, RR_T4, 4, true);
        r_shift(e, LEFT, RR_T4, RR_T4, 6);
        r_memory(e, true, 1, RR_T5, RR_T3, 1);
        r_extend(e, RR_T5, RR_T5, 6, true);
        r_binary(e, BIT_OR, RR_T4, RR_T4, RR_T5);
        r_step(e, RR_T3, RR_T3, 1);
        r_bind(e, tail);
        r_shift(e, LEFT, RR_T4, RR_T4, 6);
        r_memory(e, true, 1, RR_T5, RR_T3, 1);
        r_extend(e, RR_T5, RR_T5, 6, true);
        r_binary(e, BIT_OR, RR_T4, RR_T4, RR_T5);
        r_bind(e, decoded);
    }
#define MATCH_SPACE(first, last) \
    r_step(e, RR_T5, RR_T4, -(first)); \
    if (first == last) r_branch(e, RC_EQ, RR_T5, RR_ZERO, space); \
    else { \
        r_load(e, RR_T3, (last) - (first) + 1); \
        r_branch(e, RC_BELOW, RR_T5, RR_T3, space); \
    }
    QS_UNICODE_SPACES(MATCH_SPACE)
#undef MATCH_SPACE
    r_jump(e, done);
    r_bind(e, space);
    if (width == 2) {
        if (left) r_step(e, RR_T0, RR_T0, 2);
        r_step(e, RR_T1, RR_T1, -1);
    } else {
        if (left) r_binary(e, ADD, RR_T0, RR_T0, RR_T2);
        r_binary(e, SUB, RR_T1, RR_T1, RR_T2);
    }
    r_jump(e, loop);
    r_bind(e, done);
}

static void strip(Risc *e, RFunction *f, Instruction *op, unsigned width) {
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    if (width == 2) r_load(e, RR_T2, 2);
    else r_stride(e, f, op->a, RR_T2);
    unsigned method = op->imm & 255;
    bool unicode = width == 2 || unqualified((Type)(op->imm >> 8)) == UTF8;
    if (op->b) {
        r_move(e, RR_A0, r_read(e, f, op->b, 0, RR_A0));
        r_move(e, RR_A1, r_length(e, f, op->b, RR_A1));
        if (unicode) {
            if (method != RSTRIP) trim_scalars(e, width, true);
            if (method != LSTRIP) trim_scalars(e, width, false);
        } else {
            r_stride(e, f, op->b, RR_A2);
            if (method != RSTRIP) trim_bytes(e, true);
            if (method != LSTRIP) trim_bytes(e, false);
        }
    } else if (unicode) {
        if (method != RSTRIP) trim_unicode(e, width, true);
        if (method != LSTRIP) trim_unicode(e, width, false);
        if (width == 1 && e->strided) r_load(e, RR_T2, 1);
    } else {
        if (method != RSTRIP) trim(e, width, true);
        if (method != LSTRIP) trim(e, width, false);
    }
    if (width == 1 && e->strided) {
        r_step(e, RR_T2, RR_T2, -1);
        r_shift(e, LEFT, RR_T2, RR_T2, 32);
        r_binary(e, BIT_OR, RR_T1, RR_T1, RR_T2);
    }
    r_write(e, f, op->dst, 0, RR_T0);
    r_write(e, f, op->dst, 1, RR_T1);
}

static void consume(Risc *e, RRegister value) {
    r_memory(e, true, 1, value, RR_T0, 0);
    r_binary(e, ADD, RR_T0, RR_T0, RR_T2);
    r_step(e, RR_T1, RR_T1, -1);
}

static void continuation(Risc *e, Label *bad) {
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, bad);
    consume(e, RR_T4);
    r_shift(e, R_LSR, RR_T5, RR_T4, 6);
    r_step(e, RR_T5, RR_T5, -2);
    r_branch(e, RC_NE, RR_T5, RR_ZERO, bad);
}

static void second_byte(Risc *e, unsigned first, RCondition reject, unsigned threshold, Label *bad) {
    Label *other = r_label();
    r_step(e, RR_T5, RR_T3, -(int)first);
    r_branch(e, RC_NE, RR_T5, RR_ZERO, other);
    r_step(e, RR_T5, RR_T4, -(int)threshold);
    r_branch(e, reject, RR_T5, RR_ZERO, bad);
    r_bind(e, other);
}

static void validate(Risc *e, RFunction *f, Instruction *op) {
    Label *loop = r_label(), *done = r_label(), *bad = r_failure(e, op->token, E_ENCODING);
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    r_stride(e, f, op->a, RR_T2);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    consume(e, RR_T3);
    r_step(e, RR_T5, RR_T3, -128);
    r_branch(e, RC_LT, RR_T5, RR_ZERO, loop);
    if (unqualified(op->imm >> 8) == ASCII) r_jump(e, bad);
    else {
        r_step(e, RR_T5, RR_T3, -0xc2);
        r_branch(e, RC_LT, RR_T5, RR_ZERO, bad);
        r_step(e, RR_T5, RR_T3, -0xf5);
        r_branch(e, RC_GE, RR_T5, RR_ZERO, bad);
        continuation(e, bad);
        r_step(e, RR_T5, RR_T3, -0xe0);
        r_branch(e, RC_LT, RR_T5, RR_ZERO, loop);
        second_byte(e, 0xe0, RC_LT, 0xa0, bad);
        second_byte(e, 0xed, RC_GE, 0xa0, bad);
        second_byte(e, 0xf0, RC_LT, 0x90, bad);
        second_byte(e, 0xf4, RC_GE, 0x90, bad);
        continuation(e, bad);
        r_step(e, RR_T5, RR_T3, -0xf0);
        r_branch(e, RC_LT, RR_T5, RR_ZERO, loop);
        continuation(e, bad);
        r_jump(e, loop);
    }
    r_bind(e, done);
    r_write(e, f, op->dst, 0, r_read(e, f, op->a, 0, RR_T0));
    r_write(e, f, op->dst, 1, r_read(e, f, op->a, 1, RR_T1));
}

void r_text_method(Risc *e, RFunction *f, Instruction *op) {
    unsigned method = op->imm & 255;
    unsigned width = (unsigned)text_width(op->imm >> 8);
    if (method == STARTS || method == ENDS) compare(e, f, op, EQ, width);
    else if (method == VALIDATE) validate(e, f, op);
    else strip(e, f, op, width);
}
