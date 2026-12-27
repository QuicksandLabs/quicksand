#include "risc_frame.h"
#include "risc_float.h"
#include "listing.h"

enum {
    SAVED_LINK = 10 * 8, LIMBS = SAVED_LINK + 8, LIMB_COUNT = 86,
    END_DIGITS = R_REAL_FRAME - 32, BASE = 1000000000
};

_Static_assert(LIMBS + 4 * LIMB_COUNT + 20 <= END_DIGITS, "decimal scratch frame");

static void quotient(Risc *e, RRegister q, RRegister remainder, RRegister x, RRegister d) {
    r_binary(e, R_UDIV, q, x, d);
    if (e->arm) r_msub(e, remainder, q, d, x);
    else r_binary(e, R_UREM, remainder, x, d);
}

static void split_limbs(Risc *e) {
    Label *loop = r_label();
    r_step(e, RR_A4, RR_SP, LIMBS);
    r_move(e, RR_A3, RR_A4);
    r_load(e, RR_A5, BASE);
    r_bind(e, loop);
    quotient(e, RR_T0, RR_T1, RR_A0, RR_A5);
    r_memory(e, false, 4, RR_T1, RR_A3, 0);
    r_step(e, RR_A3, RR_A3, 4);
    r_move(e, RR_A0, RR_T0);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, loop);
}

static void scale_limbs(Risc *e) {
    Label *fraction = r_label(), *batch = r_label(), *multiply = r_label();
    Label *last = r_label(), *fives = r_label(), *power = r_label();
    Label *loop = r_label(), *more = r_label(), *done = r_label();
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, done);
    r_branch(e, RC_LT, RR_A1, RR_ZERO, fraction);
    r_move(e, RR_A6, RR_A1);
    r_move(e, RR_A1, RR_ZERO);
    r_load(e, RR_T0, 29);
    r_load(e, RR_T1, 1u << 29);
    r_jump(e, batch);
    r_bind(e, fraction);
    r_binary(e, SUB, RR_A6, RR_ZERO, RR_A1);
    r_load(e, RR_T0, 12);
    r_load(e, RR_T1, 244140625);
    r_bind(e, batch);
    r_branch(e, RC_BELOW, RR_A6, RR_T0, last);
    r_binary(e, SUB, RR_A6, RR_A6, RR_T0);
    r_jump(e, multiply);
    r_bind(e, last);
    r_load(e, RR_T1, 1);
    r_branch(e, RC_NE, RR_A1, RR_ZERO, fives);
    r_binary(e, LEFT, RR_T1, RR_T1, RR_A6);
    r_move(e, RR_A6, RR_ZERO);
    r_jump(e, multiply);
    r_bind(e, fives);
    r_load(e, RR_T2, 5);
    r_bind(e, power);
    r_binary(e, MUL, RR_T1, RR_T1, RR_T2);
    r_step(e, RR_A6, RR_A6, -1);
    r_branch(e, RC_NE, RR_A6, RR_ZERO, power);
    r_bind(e, multiply);
    r_move(e, RR_A2, RR_A4);
    r_move(e, RR_T3, RR_ZERO);
    r_bind(e, loop);
    r_memory(e, true, 4, RR_T4, RR_A2, 0);
    r_binary(e, MUL, RR_T5, RR_T4, RR_T1);
    r_binary(e, ADD, RR_T5, RR_T5, RR_T3);
    quotient(e, RR_T3, RR_T4, RR_T5, RR_A5);
    r_memory(e, false, 4, RR_T4, RR_A2, 0);
    r_step(e, RR_A2, RR_A2, 4);
    r_branch(e, RC_BELOW, RR_A2, RR_A3, loop);
    r_branch(e, RC_EQ, RR_T3, RR_ZERO, more);
    r_memory(e, false, 4, RR_T3, RR_A3, 0);
    r_step(e, RR_A3, RR_A3, 4);
    r_bind(e, more);
    r_branch(e, RC_NE, RR_A6, RR_ZERO, batch);
    r_bind(e, done);
}

static void extract_prefix(Risc *e) {
    Label *width = r_label(), *full = r_label(), *more = r_label(), *last = r_label();
    Label *power = r_label(), *sticky = r_label(), *done = r_label();
    r_step(e, RR_A3, RR_A3, -4);
    r_memory(e, true, 4, RR_A0, RR_A3, 0);
    r_binary(e, SUB, RR_T0, RR_A3, RR_A4);
    r_shift(e, R_LSR, RR_T0, RR_T0, 2);
    r_load(e, RR_T1, 9);
    r_binary(e, MUL, RR_T0, RR_T0, RR_T1);
    r_binary(e, ADD, RR_A1, RR_A1, RR_T0);
    r_load(e, RR_T2, 10);
    r_move(e, RR_T0, RR_A0);
    r_load(e, RR_A6, 19);
    r_bind(e, width);
    r_step(e, RR_A6, RR_A6, -1);
    r_step(e, RR_A1, RR_A1, 1);
    r_binary(e, R_UDIV, RR_T0, RR_T0, RR_T2);
    r_branch(e, RC_NE, RR_T0, RR_ZERO, width);
    r_move(e, RR_A2, RR_ZERO);
    r_bind(e, full);
    r_binary(e, MUL, RR_A0, RR_A0, RR_A5);
    r_branch(e, RC_EQ, RR_A3, RR_A4, more);
    r_step(e, RR_A3, RR_A3, -4);
    r_memory(e, true, 4, RR_T0, RR_A3, 0);
    r_binary(e, ADD, RR_A0, RR_A0, RR_T0);
    r_bind(e, more);
    r_step(e, RR_A6, RR_A6, -9);
    r_branch(e, RC_AT_LEAST, RR_A6, RR_T1, full);
    r_branch(e, RC_EQ, RR_A6, RR_ZERO, last);
    r_load(e, RR_T1, 1);
    r_bind(e, power);
    r_binary(e, MUL, RR_T1, RR_T1, RR_T2);
    r_step(e, RR_A6, RR_A6, -1);
    r_branch(e, RC_NE, RR_A6, RR_ZERO, power);
    r_binary(e, MUL, RR_A0, RR_A0, RR_T1);
    r_branch(e, RC_EQ, RR_A3, RR_A4, done);
    r_step(e, RR_A3, RR_A3, -4);
    r_memory(e, true, 4, RR_T0, RR_A3, 0);
    r_binary(e, R_UDIV, RR_T1, RR_A5, RR_T1);
    quotient(e, RR_T2, RR_A2, RR_T0, RR_T1);
    r_binary(e, ADD, RR_A0, RR_A0, RR_T2);
    r_bind(e, last);
    r_branch(e, RC_EQ, RR_A3, RR_A4, done);
    r_bind(e, sticky);
    r_step(e, RR_A3, RR_A3, -4);
    r_memory(e, true, 4, RR_T0, RR_A3, 0);
    r_binary(e, BIT_OR, RR_A2, RR_A2, RR_T0);
    r_branch(e, RC_NE, RR_A3, RR_A4, sticky);
    r_bind(e, done);
    r_return(e);
}

static void append_byte(Risc *e, RRegister value) {
    r_memory(e, false, 1, value, RR_S9, 0);
    r_step(e, RR_S9, RR_S9, 1);
}

static void append_literal(Risc *e, const char *text) {
    for (; *text; ++text) {
        r_load(e, RR_T5, (unsigned char)*text);
        append_byte(e, RR_T5);
    }
}

static void classify(Risc *e, Label *write) {
    Label *sign = r_label(), *absolute = r_label(), *finite = r_label(), *nonzero = r_label();
    r_shift(e, LEFT, RR_T0, RR_A0, 1);
    r_load(e, RR_T1, UINT64_C(0xffe0000000000000));
    r_branch(e, RC_AT_LEAST, RR_T1, RR_T0, sign);
    append_literal(e, "nan");
    r_jump(e, write);
    r_bind(e, sign);
    r_branch(e, RC_GE, RR_A0, RR_ZERO, absolute);
    append_literal(e, "-");
    r_bind(e, absolute);
    r_branch(e, RC_NE, RR_T1, RR_T0, finite);
    append_literal(e, "inf");
    r_jump(e, write);
    r_bind(e, finite);
    r_branch(e, RC_NE, RR_T0, RR_ZERO, nonzero);
    append_literal(e, "0.0");
    r_jump(e, write);
    r_bind(e, nonzero);
}

static void decompose(Risc *e, bool single) {
    unsigned fraction = single ? 23 : 52;
    int offset = single ? 150 : 1075;
    Label *normal = r_label(), *done = r_label();
    if (single) {
        unsigned temp = r_temporary_float(e, 0);
        r_to_float(e, temp, RR_A0, true);
        r_float(e, RF_W_FROM_S, r_physical(e, RR_A0), temp, 0, 0);
    }
    r_extend(e, RR_T0, RR_A0, single ? 31 : 63, true);
    r_extend(e, RR_S0, RR_T0, fraction, true);
    r_shift(e, R_LSR, RR_S1, RR_T0, fraction);
    r_branch(e, RC_NE, RR_S1, RR_ZERO, normal);
    r_load(e, RR_S1, (uint64_t)(1 - offset));
    r_move(e, RR_S2, RR_ZERO);
    r_jump(e, done);
    r_bind(e, normal);
    r_step(e, RR_T1, RR_S1, -1);
    r_set(e, RC_NE, RR_T1, RR_T1, RR_ZERO);
    r_set(e, RC_EQ, RR_S2, RR_S0, RR_ZERO);
    r_binary(e, BIT_AND, RR_S2, RR_S2, RR_T1);
    r_load(e, RR_T0, UINT64_C(1) << fraction);
    r_binary(e, ADD, RR_S0, RR_S0, RR_T0);
    r_step(e, RR_S1, RR_S1, -offset);
    r_bind(e, done);
}

static void boundaries(Risc *e, Label *expand) {
    Label *lower = r_label(), *upper = r_label(), *max = r_label();
    r_extend(e, RR_S3, RR_S0, 1, true);
    r_move(e, RR_A0, RR_S0);
    r_move(e, RR_A1, RR_S1);
    r_call(e, expand);
    r_move(e, RR_S5, RR_A1);
    r_load(e, RR_T1, 10);
    quotient(e, RR_S4, RR_T0, RR_A0, RR_T1);
    r_binary(e, BIT_OR, RR_S6, RR_A2, RR_T0);

    r_shift(e, LEFT, RR_A0, RR_S0, 2);
    r_step(e, RR_A0, RR_A0, -2);
    r_binary(e, ADD, RR_A0, RR_A0, RR_S2);
    r_step(e, RR_A1, RR_S1, -2);
    r_call(e, expand);
    r_load(e, RR_T1, 10);
    r_branch(e, RC_EQ, RR_A1, RR_S5, lower);
    r_load(e, RR_T1, 100);
    r_bind(e, lower);
    quotient(e, RR_S7, RR_T0, RR_A0, RR_T1);
    r_binary(e, BIT_OR, RR_T0, RR_T0, RR_A2);
    r_binary(e, BIT_OR, RR_T0, RR_T0, RR_S3);
    r_set(e, RC_NE, RR_T0, RR_T0, RR_ZERO);
    r_binary(e, ADD, RR_S7, RR_S7, RR_T0);

    r_shift(e, LEFT, RR_A0, RR_S0, 2);
    r_step(e, RR_A0, RR_A0, 2);
    r_step(e, RR_A1, RR_S1, -2);
    r_call(e, expand);
    r_branch(e, RC_NE, RR_A1, RR_S5, upper);
    r_load(e, RR_T1, 10);
    quotient(e, RR_S8, RR_T0, RR_A0, RR_T1);
    r_binary(e, BIT_OR, RR_A2, RR_A2, RR_T0);
    r_jump(e, max);
    r_bind(e, upper);
    r_move(e, RR_S8, RR_A0);
    r_bind(e, max);
    r_set(e, RC_EQ, RR_A2, RR_A2, RR_ZERO);
    r_binary(e, BIT_AND, RR_A2, RR_A2, RR_S3);
    r_binary(e, SUB, RR_S8, RR_S8, RR_A2);
}

static void shortest(Risc *e) {
    Label *loop = r_label(), *low = r_label(), *up = r_label(), *done = r_label();
    r_load(e, RR_T0, UINT64_C(100000000000000000));
    r_load(e, RR_A2, 1);
    r_load(e, RR_T1, 10);
    r_bind(e, loop);
    quotient(e, RR_A0, RR_A1, RR_S4, RR_T0);
    r_binary(e, SUB, RR_T2, RR_S4, RR_A1);
    r_binary(e, ADD, RR_T3, RR_T2, RR_T0);
    r_branch(e, RC_AT_LEAST, RR_T2, RR_S7, low);
    r_branch(e, RC_AT_LEAST, RR_S8, RR_T3, up);
    r_binary(e, R_UDIV, RR_T0, RR_T0, RR_T1);
    r_step(e, RR_A2, RR_A2, 1);
    r_jump(e, loop);
    r_bind(e, low);
    r_branch(e, RC_BELOW, RR_S8, RR_T3, done);
    r_shift(e, LEFT, RR_A1, RR_A1, 1);
    r_branch(e, RC_BELOW, RR_A1, RR_T0, done);
    r_branch(e, RC_BELOW, RR_T0, RR_A1, up);
    r_extend(e, RR_T4, RR_A0, 1, true);
    r_binary(e, BIT_OR, RR_T4, RR_T4, RR_S6);
    r_branch(e, RC_EQ, RR_T4, RR_ZERO, done);
    r_bind(e, up);
    r_step(e, RR_A0, RR_A0, 1);
    r_bind(e, done);
}

static void digits(Risc *e) {
    Label *loop = r_label(), *trim = r_label();
    r_step(e, RR_S2, RR_SP, END_DIGITS);
    r_move(e, RR_S3, RR_S2);
    r_load(e, RR_T1, 10);
    r_bind(e, loop);
    quotient(e, RR_T2, RR_T0, RR_A0, RR_T1);
    r_step(e, RR_T0, RR_T0, '0');
    r_step(e, RR_S2, RR_S2, -1);
    r_memory(e, false, 1, RR_T0, RR_S2, 0);
    r_move(e, RR_A0, RR_T2);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, loop);
    r_binary(e, SUB, RR_T0, RR_S3, RR_S2);
    r_binary(e, SUB, RR_T0, RR_T0, RR_A2);
    r_binary(e, ADD, RR_S5, RR_S5, RR_T0);
    r_load(e, RR_T1, '0');
    r_bind(e, trim);
    r_step(e, RR_S3, RR_S3, -1);
    r_memory(e, true, 1, RR_T0, RR_S3, 0);
    r_branch(e, RC_EQ, RR_T0, RR_T1, trim);
    r_step(e, RR_S3, RR_S3, 1);
}

static void next_digit(Risc *e) {
    r_memory(e, true, 1, RR_T4, RR_S2, 0);
    r_step(e, RR_S2, RR_S2, 1);
    append_byte(e, RR_T4);
}

static void trailing_digits(Risc *e) {
    Label *loop = r_label();
    r_bind(e, loop);
    next_digit(e);
    r_branch(e, RC_NE, RR_S2, RR_S3, loop);
}

static void fixed(Risc *e, Label *write) {
    Label *whole = r_label(), *advance = r_label(), *padding = r_label(), *point = r_label();
    Label *fraction = r_label(), *zeros = r_label(), *rest = r_label();
    r_branch(e, RC_LT, RR_ZERO, RR_S5, whole);
    append_literal(e, "0");
    r_jump(e, point);
    r_bind(e, whole);
    r_branch(e, RC_EQ, RR_S2, RR_S3, padding);
    next_digit(e);
    r_jump(e, advance);
    r_bind(e, padding);
    append_literal(e, "0");
    r_bind(e, advance);
    r_step(e, RR_S5, RR_S5, -1);
    r_branch(e, RC_NE, RR_S5, RR_ZERO, whole);
    r_bind(e, point);
    append_literal(e, ".");
    r_branch(e, RC_NE, RR_S2, RR_S3, fraction);
    append_literal(e, "0");
    r_jump(e, write);
    r_bind(e, fraction);
    r_branch(e, RC_EQ, RR_S5, RR_ZERO, rest);
    r_bind(e, zeros);
    append_literal(e, "0");
    r_step(e, RR_S5, RR_S5, 1);
    r_branch(e, RC_NE, RR_S5, RR_ZERO, zeros);
    r_bind(e, rest);
    trailing_digits(e);
    r_jump(e, write);
}

static void scientific(Risc *e) {
    Label *exponent = r_label(), *positive = r_label(), *hundreds = r_label(), *tens = r_label();
    next_digit(e);
    r_branch(e, RC_EQ, RR_S2, RR_S3, exponent);
    append_literal(e, ".");
    trailing_digits(e);
    r_bind(e, exponent);
    append_literal(e, "e");
    r_step(e, RR_S5, RR_S5, -1);
    r_branch(e, RC_GE, RR_S5, RR_ZERO, positive);
    append_literal(e, "-");
    r_binary(e, SUB, RR_S5, RR_ZERO, RR_S5);
    r_jump(e, hundreds);
    r_bind(e, positive);
    append_literal(e, "+");
    r_bind(e, hundreds);
    r_load(e, RR_T0, 100);
    r_branch(e, RC_BELOW, RR_S5, RR_T0, tens);
    quotient(e, RR_T1, RR_S5, RR_S5, RR_T0);
    r_step(e, RR_T1, RR_T1, '0');
    append_byte(e, RR_T1);
    r_bind(e, tens);
    r_load(e, RR_T0, 10);
    quotient(e, RR_T1, RR_T2, RR_S5, RR_T0);
    r_step(e, RR_T1, RR_T1, '0');
    r_step(e, RR_T2, RR_T2, '0');
    append_byte(e, RR_T1);
    append_byte(e, RR_T2);
}

static void saved(Risc *e, bool restore) {
    for (unsigned n = 0; n < 10; ++n)
        r_memory(e, restore, 8, (RRegister)(RR_S0 + n), RR_SP, n * 8);
    r_memory(e, restore, 8, RR_LR, RR_SP, SAVED_LINK);
}

static void real_text(Risc *e) {
    r_bind(e, &e->real_text);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A2, RR_SP, 8);
    r_memory(e, false, 8, RR_A3, RR_SP, 16);
    r_load(e, RR_A7, 0);
    r_call(e, &e->real_core);
    Label *done = r_label();
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, done);
    r_memory(e, false, 8, RR_A0, RR_SP, 24);
    r_move(e, RR_A2, RR_A0);
    r_move(e, RR_A3, RR_A1);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_call(e, &e->heap_extend);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A0, RR_SP, 24);
    r_call(e, &e->heap_release);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_bind(e, done);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
    list_region(e->program, e->real_text.position, e->code.size, "rt_real_text");
}

void r_real_output(Risc *e) {
    unsigned entries = e->prints_real + e->reports_real + e->formats_real;
    size_t start = 0;
    bool shared = entries > 1;
    Label *core = &e->real_core;
    if (e->formats_real) real_text(e);
    if (shared) {
        if (e->reports_real) {
            r_bind(e, &e->report_real);
            r_load(e, RR_A7, 2);
            r_jump(e, core);
            list_region(e->program, e->report_real.position, e->code.size, "rt_report_real");
        }
        if (e->prints_real) {
            start = e->code.size;
            r_bind(e, &e->real);
            r_load(e, RR_A7, 1);
            r_jump(e, core);
        }
    }
    Label *write = r_label(), *wide = r_label(), *convert = r_label();
    Label *expand = r_label(), *sci = r_label(), *finish = r_label();
    Label *entry = shared || e->formats_real ? core : e->prints_real ? &e->real : &e->report_real;
    bool diagnostic = !shared && !e->prints_real && !e->formats_real;
    if (!start) start = e->code.size;
    r_bind(e, entry);
    r_step(e, RR_SP, RR_SP, -R_REAL_FRAME);
    saved(e, false);
    r_step(e, RR_S9, RR_SP, END_DIGITS);
    classify(e, write);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, wide);
    decompose(e, true);
    r_jump(e, convert);
    r_bind(e, wide);
    decompose(e, false);
    r_bind(e, convert);
    boundaries(e, expand);
    shortest(e);
    digits(e);
    r_load(e, RR_T0, (uint64_t)-3);
    r_branch(e, RC_LT, RR_S5, RR_T0, sci);
    r_load(e, RR_T0, 16);
    r_branch(e, RC_LT, RR_T0, RR_S5, sci);
    fixed(e, write);
    r_bind(e, sci);
    scientific(e);
    r_bind(e, write);
    r_step(e, RR_A1, RR_SP, END_DIGITS);
    r_binary(e, SUB, RR_A2, RR_S9, RR_A1);
    if (e->formats_real) {
        Label *output = r_label();
        r_branch(e, RC_NE, RR_A7, RR_ZERO, output);
        r_move(e, RR_A0, RR_A1);
        r_move(e, RR_A1, RR_A2);
        r_move(e, RR_A2, RR_ZERO);
        r_move(e, RR_A3, RR_ZERO);
        r_call(e, &e->heap_join);
        r_jump(e, finish);
        r_bind(e, output);
    }
    if (shared) r_move(e, RR_A0, RR_A7);
    else r_load(e, RR_A0, diagnostic ? 2 : 1);
    r_call(e, &e->writer);
    r_bind(e, finish);
    saved(e, true);
    r_step(e, RR_SP, RR_SP, R_REAL_FRAME);
    r_return(e);
    list_region(e->program, start, e->code.size, diagnostic ? "rt_report_real" : "rt_real");
    r_bind(e, expand);
    split_limbs(e);
    scale_limbs(e);
    extract_prefix(e);
    list_region(e->program, expand->position, e->code.size, "rt_real_prefix");
}
