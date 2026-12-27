#include "risc_frame.h"
#include "../runtime/case_tables.h"

enum {
    CASE_SCALAR = 80, CASE_WIDTH = 88, CASE_MAPPED = 96, CASE_FRAME = 128,
    CASE_SAVED = 9
};

typedef struct {
    size_t upper, lower, cased, ignorable;
} CaseData;

static size_t case_table(Risc *e, const void *data, size_t bytes) {
    size_t at = (e->data.size + 7) & ~(size_t)7;
    uint64_t zero = 0;
    append(&e->data, &zero, at - e->data.size);
    append(&e->data, data, bytes);
    return at;
}

static void decode(Risc *e, Label *entry, bool wide) {
    Label *bad = r_label();
    r_bind(e, entry);
    if (wide) {
        Label *pair = r_label();
        r_shift(e, LEFT, RR_T0, RR_A0, 1);
        r_binary(e, ADD, RR_T0, RR_S0, RR_T0);
        r_memory(e, true, 2, RR_T1, RR_T0, 0);
        r_load(e, RR_T2, 0xF800);
        r_binary(e, BIT_AND, RR_T2, RR_T1, RR_T2);
        r_load(e, RR_T3, 0xD800);
        r_branch(e, RC_EQ, RR_T2, RR_T3, pair);
        r_move(e, RR_A0, RR_T1);
        r_load(e, RR_A1, 1);
        r_return(e);
        r_bind(e, pair);
        r_load(e, RR_T2, 0xDC00);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_T2, bad);
        r_step(e, RR_T2, RR_A0, 1);
        r_branch(e, RC_AT_LEAST, RR_T2, RR_S1, bad);
        r_memory(e, true, 2, RR_T3, RR_T0, 2);
        r_load(e, RR_T2, 0xFC00);
        r_binary(e, BIT_AND, RR_T2, RR_T3, RR_T2);
        r_load(e, RR_T4, 0xDC00);
        r_branch(e, RC_NE, RR_T2, RR_T4, bad);
        r_load(e, RR_T4, 0xD800);
        r_binary(e, SUB, RR_T1, RR_T1, RR_T4);
        r_shift(e, LEFT, RR_T1, RR_T1, 10);
        r_load(e, RR_T4, 0xDC00);
        r_binary(e, SUB, RR_T3, RR_T3, RR_T4);
        r_binary(e, ADD, RR_T1, RR_T1, RR_T3);
        r_load(e, RR_T4, 0x10000);
        r_binary(e, ADD, RR_A0, RR_T1, RR_T4);
        r_load(e, RR_A1, 2);
        r_return(e);
    } else {
        Label *two = r_label(), *three = r_label(), *four = r_label(), *rest = r_label(), *loop = r_label();
        r_binary(e, ADD, RR_T0, RR_S0, RR_A0);
        r_binary(e, SUB, RR_T5, RR_S1, RR_A0);
        r_memory(e, true, 1, RR_T1, RR_T0, 0);
        r_load(e, RR_T2, 0x80);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_T2, two);
        r_move(e, RR_A0, RR_T1);
        r_load(e, RR_A1, 1);
        r_return(e);
        r_bind(e, two);
        r_load(e, RR_T2, 0xC2);
        r_branch(e, RC_BELOW, RR_T1, RR_T2, bad);
        r_load(e, RR_T2, 0xE0);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_T2, three);
        r_load(e, RR_T3, 2);
        r_load(e, RR_T2, 0x1F);
        r_jump(e, rest);
        r_bind(e, three);
        r_load(e, RR_T2, 0xF0);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_T2, four);
        r_load(e, RR_T3, 3);
        r_load(e, RR_T2, 0x0F);
        r_jump(e, rest);
        r_bind(e, four);
        r_load(e, RR_T2, 0xF5);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_T2, bad);
        r_load(e, RR_T3, 4);
        r_load(e, RR_T2, 0x07);
        r_bind(e, rest);
        r_branch(e, RC_BELOW, RR_T5, RR_T3, bad);
        r_binary(e, BIT_AND, RR_T1, RR_T1, RR_T2);
        r_load(e, RR_T4, 1);
        r_bind(e, loop);
        Label *decoded = r_label();
        r_branch(e, RC_EQ, RR_T4, RR_T3, decoded);
        r_binary(e, ADD, RR_T2, RR_T0, RR_T4);
        r_memory(e, true, 1, RR_T2, RR_T2, 0);
        r_load(e, RR_T5, 0xC0);
        r_binary(e, BIT_AND, RR_T5, RR_T2, RR_T5);
        r_load(e, RR_A1, 0x80);
        r_branch(e, RC_NE, RR_T5, RR_A1, bad);
        r_shift(e, LEFT, RR_T1, RR_T1, 6);
        r_load(e, RR_T5, 0x3F);
        r_binary(e, BIT_AND, RR_T2, RR_T2, RR_T5);
        r_binary(e, BIT_OR, RR_T1, RR_T1, RR_T2);
        r_step(e, RR_T4, RR_T4, 1);
        r_jump(e, loop);
        r_bind(e, decoded);
        r_move(e, RR_A0, RR_T1);
        r_move(e, RR_A1, RR_T3);
        r_return(e);
    }
    r_bind(e, bad);
    r_move(e, RR_A0, RR_ZERO);
    r_move(e, RR_A1, RR_ZERO);
    r_return(e);
}

static void ranges(Risc *e, Label *entry) {
    Label *loop = r_label(), *below = r_label(), *absent = r_label();
    r_bind(e, entry);
    r_move(e, RR_T0, RR_ZERO);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_A2, absent);
    r_binary(e, ADD, RR_T2, RR_T0, RR_A2);
    r_shift(e, R_LSR, RR_T2, RR_T2, 1);
    r_shift(e, LEFT, RR_T3, RR_T2, 3);
    r_binary(e, ADD, RR_T3, RR_A1, RR_T3);
    r_memory(e, true, 4, RR_T4, RR_T3, 0);
    r_branch(e, RC_BELOW, RR_A0, RR_T4, below);
    r_memory(e, true, 4, RR_T4, RR_T3, 4);
    Label *inside = r_label();
    r_branch(e, RC_AT_LEAST, RR_T4, RR_A0, inside);
    r_step(e, RR_T0, RR_T2, 1);
    r_jump(e, loop);
    r_bind(e, below);
    r_move(e, RR_A2, RR_T2);
    r_jump(e, loop);
    r_bind(e, inside);
    r_load(e, RR_A0, 1);
    r_return(e);
    r_bind(e, absent);
    r_move(e, RR_A0, RR_ZERO);
    r_return(e);
}

static void mapping(Risc *e, Label *entry) {
    Label *loop = r_label(), *below = r_label(), *absent = r_label(), *found = r_label();
    r_bind(e, entry);
    r_move(e, RR_T0, RR_ZERO);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_A2, absent);
    r_binary(e, ADD, RR_T2, RR_T0, RR_A2);
    r_shift(e, R_LSR, RR_T2, RR_T2, 1);
    r_shift(e, LEFT, RR_T3, RR_T2, 4);
    r_binary(e, ADD, RR_T3, RR_A1, RR_T3);
    r_memory(e, true, 4, RR_T4, RR_T3, 0);
    r_branch(e, RC_BELOW, RR_A0, RR_T4, below);
    r_branch(e, RC_EQ, RR_A0, RR_T4, found);
    r_step(e, RR_T0, RR_T2, 1);
    r_jump(e, loop);
    r_bind(e, below);
    r_move(e, RR_A2, RR_T2);
    r_jump(e, loop);
    r_bind(e, found);
    r_move(e, RR_A0, RR_T3);
    r_return(e);
    r_bind(e, absent);
    r_move(e, RR_A0, RR_ZERO);
    r_return(e);
}

static void encode(Risc *e, Label *entry, bool wide) {
    r_bind(e, entry);
    if (wide) {
        Label *pair = r_label();
        r_shift(e, LEFT, RR_T0, RR_S4, 1);
        r_binary(e, ADD, RR_T0, RR_S3, RR_T0);
        r_load(e, RR_T1, 0x10000);
        r_branch(e, RC_AT_LEAST, RR_A0, RR_T1, pair);
        r_memory(e, false, 2, RR_A0, RR_T0, 0);
        r_step(e, RR_S4, RR_S4, 1);
        r_return(e);
        r_bind(e, pair);
        r_binary(e, SUB, RR_A0, RR_A0, RR_T1);
        r_shift(e, R_LSR, RR_T2, RR_A0, 10);
        r_load(e, RR_T3, 0xD800);
        r_binary(e, ADD, RR_T2, RR_T2, RR_T3);
        r_memory(e, false, 2, RR_T2, RR_T0, 0);
        r_load(e, RR_T3, 0x3FF);
        r_binary(e, BIT_AND, RR_T2, RR_A0, RR_T3);
        r_load(e, RR_T3, 0xDC00);
        r_binary(e, ADD, RR_T2, RR_T2, RR_T3);
        r_memory(e, false, 2, RR_T2, RR_T0, 2);
        r_step(e, RR_S4, RR_S4, 2);
        r_return(e);
        return;
    }
    Label *two = r_label(), *three = r_label(), *four = r_label();
    r_binary(e, ADD, RR_T0, RR_S3, RR_S4);
    r_load(e, RR_T1, 0x80);
    r_branch(e, RC_AT_LEAST, RR_A0, RR_T1, two);
    r_memory(e, false, 1, RR_A0, RR_T0, 0);
    r_step(e, RR_S4, RR_S4, 1);
    r_return(e);
    static const unsigned limits[] = {0x800, 0x10000};
    static const unsigned leads[] = {0xC0, 0xE0, 0xF0};
    Label *sizes[] = {two, three, four};
    for (unsigned n = 2; n <= 4; ++n) {
        r_bind(e, sizes[n - 2]);
        if (n < 4) {
            r_load(e, RR_T1, limits[n - 2]);
            r_branch(e, RC_AT_LEAST, RR_A0, RR_T1, sizes[n - 1]);
        }
        r_shift(e, R_LSR, RR_T2, RR_A0, 6 * (n - 1));
        r_load(e, RR_T3, leads[n - 2]);
        r_binary(e, BIT_OR, RR_T2, RR_T2, RR_T3);
        r_memory(e, false, 1, RR_T2, RR_T0, 0);
        for (unsigned k = 1; k < n; ++k) {
            r_shift(e, R_LSR, RR_T2, RR_A0, 6 * (n - 1 - k));
            r_load(e, RR_T3, 0x3F);
            r_binary(e, BIT_AND, RR_T2, RR_T2, RR_T3);
            r_load(e, RR_T3, 0x80);
            r_binary(e, BIT_OR, RR_T2, RR_T2, RR_T3);
            r_memory(e, false, 1, RR_T2, RR_T0, k);
        }
        r_step(e, RR_S4, RR_S4, (int)n);
        r_return(e);
    }
}

static void lookup(Risc *e, Label *table, size_t at, size_t count) {
    r_address(e, RR_A1, at);
    r_load(e, RR_A2, count);
    r_call(e, table);
}

void r_unicode_case(Risc *e, bool wide) {
    CaseData d = {
        case_table(e, upper_mappings, sizeof(upper_mappings)),
        case_table(e, lower_mappings, sizeof(lower_mappings)),
        case_table(e, cased_ranges, sizeof(cased_ranges)),
        case_table(e, ignorable_ranges, sizeof(ignorable_ranges)),
    };
    size_t uppers = sizeof(upper_mappings) / sizeof(*upper_mappings);
    size_t lowers = sizeof(lower_mappings) / sizeof(*lower_mappings);
    size_t cased = sizeof(cased_ranges) / sizeof(*cased_ranges) / 2;
    size_t ignorable = sizeof(ignorable_ranges) / sizeof(*ignorable_ranges) / 2;
    unsigned shift = wide;
    Label *decoder = r_label(), *encoder = r_label(), *range = r_label(), *mapper = r_label();
    Label *loop = r_label(), *done = r_label(), *none = r_label(), *raw = r_label(), *mapped = r_label();
    Label *ascii = r_label(), *table = r_label(), *emit = r_label(), *keep_case = r_label();
    Label *sigma = r_label(), *sigma_loop = r_label(), *sigma_true = r_label(), *sigma_false = r_label();
    Label *chosen = r_label();
    r_bind(e, &e->unicode_case[wide]);
    r_step(e, RR_SP, RR_SP, -CASE_FRAME);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < CASE_SAVED; ++k) r_memory(e, false, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * k);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_move(e, RR_S2, RR_A2);
    r_load(e, RR_T0, 3u << shift);
    r_binary(e, MUL, RR_A0, RR_A1, RR_T0);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
    r_move(e, RR_S3, RR_A0);
    r_move(e, RR_S4, RR_ZERO);
    r_move(e, RR_S5, RR_ZERO);
    r_move(e, RR_S6, RR_ZERO);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_S5, RR_S1, done);
    r_move(e, RR_A0, RR_S5);
    r_call(e, decoder);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, raw);
    r_memory(e, false, 8, RR_A0, RR_SP, CASE_SCALAR);
    r_memory(e, false, 8, RR_A1, RR_SP, CASE_WIDTH);
    r_memory(e, false, 8, RR_A0, RR_SP, CASE_MAPPED);
    r_memory(e, false, 8, RR_ZERO, RR_SP, CASE_MAPPED + 8);
    r_memory(e, false, 8, RR_ZERO, RR_SP, CASE_MAPPED + 16);
    r_load(e, RR_T0, 0x80);
    r_branch(e, RC_BELOW, RR_A0, RR_T0, ascii);
    r_branch(e, RC_NE, RR_S2, RR_ZERO, table);
    r_load(e, RR_T0, 0x3A3);
    r_branch(e, RC_NE, RR_A0, RR_T0, table);
    r_branch(e, RC_EQ, RR_S6, RR_ZERO, table);
    r_binary(e, ADD, RR_S7, RR_S5, RR_A1);
    r_jump(e, sigma);
    r_bind(e, sigma_true);
    r_load(e, RR_T0, 0x3C2);
    r_memory(e, false, 8, RR_T0, RR_SP, CASE_MAPPED);
    r_jump(e, chosen);
    r_bind(e, sigma_false);
    r_memory(e, true, 8, RR_A0, RR_SP, CASE_SCALAR);
    r_bind(e, table);
    r_branch(e, RC_EQ, RR_S2, RR_ZERO, keep_case);
    r_address(e, RR_A1, d.upper);
    r_load(e, RR_A2, uppers);
    Label *search = r_label();
    r_jump(e, search);
    r_bind(e, keep_case);
    r_address(e, RR_A1, d.lower);
    r_load(e, RR_A2, lowers);
    r_bind(e, search);
    r_call(e, mapper);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, chosen);
    for (unsigned k = 0; k < 3; ++k) {
        r_memory(e, true, 4, RR_T0, RR_A0, 4 + 4 * k);
        r_memory(e, false, 8, RR_T0, RR_SP, CASE_MAPPED + 8 * k);
    }
    r_jump(e, chosen);
    r_bind(e, ascii);
    r_load(e, RR_T1, 'a');
    Label *upper_ascii = r_label(), *ascii_done = r_label();
    r_branch(e, RC_NE, RR_S2, RR_ZERO, upper_ascii);
    r_load(e, RR_T1, 'A');
    r_bind(e, upper_ascii);
    r_binary(e, SUB, RR_T2, RR_A0, RR_T1);
    r_load(e, RR_T3, 26);
    r_branch(e, RC_AT_LEAST, RR_T2, RR_T3, ascii_done);
    r_load(e, RR_T3, 32);
    r_binary(e, BIT_XOR, RR_T2, RR_A0, RR_T3);
    r_memory(e, false, 8, RR_T2, RR_SP, CASE_MAPPED);
    r_bind(e, ascii_done);
    r_bind(e, chosen);
    r_memory(e, true, 8, RR_A0, RR_SP, CASE_SCALAR);
    lookup(e, range, d.ignorable, ignorable);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, mapped);
    r_memory(e, true, 8, RR_A0, RR_SP, CASE_SCALAR);
    lookup(e, range, d.cased, cased);
    r_move(e, RR_S6, RR_A0);
    r_bind(e, mapped);
    r_memory(e, true, 8, RR_A0, RR_SP, CASE_MAPPED);
    r_call(e, encoder);
    for (unsigned k = 1; k < 3; ++k) {
        r_memory(e, true, 8, RR_A0, RR_SP, CASE_MAPPED + 8 * k);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, emit);
        r_call(e, encoder);
    }
    r_bind(e, emit);
    r_memory(e, true, 8, RR_T0, RR_SP, CASE_WIDTH);
    r_binary(e, ADD, RR_S5, RR_S5, RR_T0);
    r_jump(e, loop);
    r_bind(e, raw);
    r_shift(e, LEFT, RR_T0, RR_S5, shift);
    r_binary(e, ADD, RR_T0, RR_S0, RR_T0);
    r_memory(e, true, 1u << shift, RR_T1, RR_T0, 0);
    r_shift(e, LEFT, RR_T0, RR_S4, shift);
    r_binary(e, ADD, RR_T0, RR_S3, RR_T0);
    r_memory(e, false, 1u << shift, RR_T1, RR_T0, 0);
    r_step(e, RR_S4, RR_S4, 1);
    r_step(e, RR_S5, RR_S5, 1);
    r_move(e, RR_S6, RR_ZERO);
    r_jump(e, loop);
    r_bind(e, sigma);
    r_bind(e, sigma_loop);
    r_branch(e, RC_AT_LEAST, RR_S7, RR_S1, sigma_true);
    r_move(e, RR_A0, RR_S7);
    r_call(e, decoder);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, sigma_true);
    r_binary(e, ADD, RR_S7, RR_S7, RR_A1);
    r_memory(e, false, 8, RR_A0, RR_SP, CASE_FRAME - 8);
    lookup(e, range, d.ignorable, ignorable);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, sigma_loop);
    r_memory(e, true, 8, RR_A0, RR_SP, CASE_FRAME - 8);
    lookup(e, range, d.cased, cased);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, sigma_false);
    r_jump(e, sigma_true);
    r_bind(e, done);
    r_move(e, RR_A0, RR_S3);
    r_move(e, RR_A1, RR_S4);
    r_bind(e, none);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < CASE_SAVED; ++k) r_memory(e, true, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * k);
    r_step(e, RR_SP, RR_SP, CASE_FRAME);
    r_return(e);
    decode(e, decoder, wide);
    encode(e, encoder, wide);
    ranges(e, range);
    mapping(e, mapper);
}
