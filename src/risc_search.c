#include "risc_frame.h"
#include "listing.h"

static void unit(Risc *e, unsigned width, RRegister value, RRegister index, bool needle) {
    RRegister stride = needle ? RR_A5 : RR_A4;
    RRegister start = needle ? RR_A2 : RR_A0;
    if (width == 2) {
        r_shift(e, LEFT, value, index, 1);
        index = value;
    } else if (e->strided) {
        r_binary(e, MUL, value, index, stride);
        index = value;
    }
    r_binary(e, ADD, value, start, index);
    r_memory(e, true, width, value, value, 0);
}

static void split_point(Risc *e, unsigned width, bool reverse) {
    Label *loop = r_label(), *done = r_label(), *unequal = r_label();
    Label *increase = r_label(), *right = r_label();
    r_load(e, RR_T0, UINT64_MAX);
    r_move(e, RR_T1, RR_ZERO);
    r_load(e, RR_T2, 1);
    r_load(e, RR_T3, 1);
    r_bind(e, loop);
    r_binary(e, ADD, RR_T4, RR_T1, RR_T2);
    r_branch(e, RC_AT_LEAST, RR_T4, RR_A3, done);
    unit(e, width, RR_T4, RR_T4, true);
    r_binary(e, ADD, RR_T5, RR_T0, RR_T2);
    unit(e, width, RR_T5, RR_T5, true);
    r_branch(e, RC_NE, RR_T4, RR_T5, unequal);
    r_branch(e, RC_NE, RR_T2, RR_T3, increase);
    r_binary(e, ADD, RR_T1, RR_T1, RR_T3);
    r_load(e, RR_T2, 1);
    r_jump(e, loop);
    r_bind(e, increase);
    r_step(e, RR_T2, RR_T2, 1);
    r_jump(e, loop);
    r_bind(e, unequal);
    r_branch(e, RC_BELOW, reverse ? RR_T5 : RR_T4, reverse ? RR_T4 : RR_T5, right);
    r_move(e, RR_T0, RR_T1);
    r_step(e, RR_T1, RR_T1, 1);
    r_load(e, RR_T2, 1);
    r_load(e, RR_T3, 1);
    r_jump(e, loop);
    r_bind(e, right);
    r_binary(e, ADD, RR_T1, RR_T1, RR_T2);
    r_load(e, RR_T2, 1);
    r_binary(e, SUB, RR_T3, RR_T1, RR_T0);
    r_jump(e, loop);
    r_bind(e, done);
    r_step(e, RR_T0, RR_T0, 1);
}

static void prepare(Risc *e, unsigned width) {
    Label *check = r_label(), *loop = r_label(), *repeat = r_label();
    Label *separate = r_label(), *done = r_label();
    split_point(e, width, false);
    r_move(e, RR_S0, RR_T0);
    r_move(e, RR_S1, RR_T3);
    split_point(e, width, true);
    r_branch(e, RC_BELOW, RR_T0, RR_S0, check);
    r_move(e, RR_S0, RR_T0);
    r_move(e, RR_S1, RR_T3);
    r_bind(e, check);
    r_binary(e, ADD, RR_T0, RR_S0, RR_S1);
    r_branch(e, RC_BELOW, RR_A3, RR_T0, separate);
    r_move(e, RR_T0, RR_ZERO);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T0, RR_S0, repeat);
    unit(e, width, RR_T1, RR_T0, true);
    r_binary(e, ADD, RR_T2, RR_T0, RR_S1);
    unit(e, width, RR_T2, RR_T2, true);
    r_branch(e, RC_NE, RR_T1, RR_T2, separate);
    r_step(e, RR_T0, RR_T0, 1);
    r_jump(e, loop);
    r_bind(e, repeat);
    r_binary(e, SUB, RR_S2, RR_A3, RR_S1);
    r_jump(e, done);
    r_bind(e, separate);
    r_move(e, RR_S2, RR_ZERO);
    r_binary(e, SUB, RR_S1, RR_A3, RR_S0);
    r_step(e, RR_S1, RR_S1, 1);
    r_branch(e, RC_AT_LEAST, RR_S1, RR_S0, done);
    r_move(e, RR_S1, RR_S0);
    r_bind(e, done);
}

static void check_units(Risc *e, unsigned width, Label *different) {
    r_binary(e, ADD, RR_T0, RR_S3, RR_S5);
    unit(e, width, RR_T0, RR_T0, false);
    unit(e, width, RR_T1, RR_S5, true);
    r_branch(e, RC_NE, RR_T0, RR_T1, different);
}

static void scan(Risc *e, unsigned width, Label *end) {
    Label *loop = r_label(), *right = r_label(), *left = r_label(), *back = r_label();
    Label *match = r_label(), *found = r_label(), *reset = r_label();
    Label *miss_left = r_label(), *miss_right = r_label();
    r_move(e, RR_S3, RR_ZERO);
    r_move(e, RR_S4, RR_ZERO);
    r_bind(e, loop);
    r_branch(e, RC_BELOW, RR_A1, RR_S3, end);
    r_move(e, RR_S5, RR_S0);
    r_branch(e, RC_AT_LEAST, RR_S5, RR_S4, right);
    r_move(e, RR_S5, RR_S4);
    r_bind(e, right);
    r_branch(e, RC_EQ, RR_S5, RR_A3, left);
    check_units(e, width, miss_right);
    r_step(e, RR_S5, RR_S5, 1);
    r_jump(e, right);
    r_bind(e, left);
    r_move(e, RR_S5, RR_S0);
    r_bind(e, back);
    r_branch(e, RC_AT_LEAST, RR_S4, RR_S5, match);
    r_step(e, RR_S5, RR_S5, -1);
    check_units(e, width, miss_left);
    r_jump(e, back);
    r_bind(e, match);
    r_branch(e, RC_EQ, RR_A6, RR_ZERO, found);
    r_step(e, RR_A7, RR_A7, 1);
    r_binary(e, ADD, RR_S3, RR_S3, RR_A3);
    r_jump(e, reset);
    r_bind(e, found);
    r_move(e, RR_A7, RR_S3);
    r_jump(e, end);
    r_bind(e, miss_left);
    r_binary(e, ADD, RR_S3, RR_S3, RR_S1);
    r_move(e, RR_S4, RR_S2);
    r_jump(e, loop);
    r_bind(e, miss_right);
    r_binary(e, SUB, RR_T0, RR_S5, RR_S0);
    r_step(e, RR_T0, RR_T0, 1);
    r_binary(e, ADD, RR_S3, RR_S3, RR_T0);
    r_bind(e, reset);
    r_move(e, RR_S4, RR_ZERO);
    r_jump(e, loop);
}

void r_search_helper(Risc *e, unsigned width) {
    Label *entry = e->search + width - 1;
    Label *nonempty = r_label(), *end = r_label(), *result = r_label(), *zero = r_label();
    r_bind(e, entry);
    r_branch(e, RC_NE, RR_A3, RR_ZERO, nonempty);
    r_branch(e, RC_EQ, RR_A6, RR_ZERO, zero);
    r_step(e, RR_A0, RR_A1, 1);
    r_return(e);
    r_bind(e, zero);
    r_move(e, RR_A0, RR_ZERO);
    r_return(e);
    r_bind(e, nonempty);
    r_step(e, RR_A7, RR_A6, -1);
    r_branch(e, RC_BELOW, RR_A1, RR_A3, result);
    r_binary(e, SUB, RR_A1, RR_A1, RR_A3);
    r_step(e, RR_SP, RR_SP, -R_SEARCH_FRAME);
    for (unsigned k = 0; k < 6; ++k)
        r_memory(e, false, 8, (RRegister)(RR_S0 + k), RR_SP, k * 8);
    prepare(e, width);
    scan(e, width, end);
    r_bind(e, end);
    for (unsigned k = 0; k < 6; ++k)
        r_memory(e, true, 8, (RRegister)(RR_S0 + k), RR_SP, k * 8);
    r_step(e, RR_SP, RR_SP, R_SEARCH_FRAME);
    r_bind(e, result);
    r_move(e, RR_A0, RR_A7);
    r_return(e);
    list_region(e->program, entry->position, e->code.size, width == 2 ? "rt_search16" : "rt_search8");
}

void r_search(Risc *e, RFunction *f, Instruction *op) {
    bool membership = op->op == SUBSTRING;
    unsigned width = membership ? (op->imm & WIDE_TEXT ? 2 : 1) : (unsigned)text_width(op->imm & 255);
    int haystack = membership ? op->b : op->a, needle = membership ? op->a : op->b;
    r_move(e, RR_A0, r_read(e, f, haystack, 0, RR_T0));
    r_move(e, RR_A1, r_length(e, f, haystack, RR_T1));
    r_move(e, RR_A2, r_read(e, f, needle, 0, RR_T0));
    r_move(e, RR_A3, r_length(e, f, needle, RR_T1));
    if (width == 1 && e->strided) {
        r_stride(e, f, haystack, RR_A4);
        r_stride(e, f, needle, RR_A5);
    }
    r_load(e, RR_A6, op->op == COUNT);
    r_call(e, e->search + width - 1);
    if (op->op == FIND) r_branch(e, RC_LT, RR_A0, RR_ZERO, r_failure(e, op->token, R_ABSENT));
    if (membership)
        r_set(e, op->imm & 1 ? RC_LT : RC_GE, RR_A0, RR_A0, RR_ZERO);
    r_write(e, f, op->dst, 0, RR_A0);
    if (f->handlers) r_success(e);
}
