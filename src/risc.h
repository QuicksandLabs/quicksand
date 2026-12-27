#ifndef QS_RISC_H
#define QS_RISC_H

#include "compiler.h"

typedef enum {
    RR_A0, RR_A1, RR_A2, RR_A3, RR_A4, RR_A5, RR_A6, RR_A7,
    RR_T0, RR_T1, RR_T2, RR_T3, RR_T4, RR_T5,
    RR_S0, RR_S1, RR_S2, RR_S3, RR_S4, RR_S5, RR_S6, RR_S7, RR_S8, RR_S9, RR_LIMIT,
    RR_SP, RR_LR, RR_ZERO, RR_SERVICE, RR_IP
} RRegister;

typedef enum {
    RC_EQ, RC_NE, RC_BELOW, RC_AT_LEAST, RC_LT, RC_GE, RC_OVERFLOW
} RCondition;

typedef enum {
    RN_DUP_BYTES, RN_ZERO_WORDS, RN_LOAD_BYTES, RN_EQ_BYTES,
    RN_SUM_BYTES, RN_ACCUMULATE, RN_SUM_WORDS, RN_EXTRACT,
    RN_COUNT_BITS, RN_SUM_LOWER, RN_FIRST_BYTE
} RNeon;

enum { R_HEAP_WORDS = 30, R_HEAP_ROOM = 8 * 29 };

enum { R_LSR = CONTAINS + 1, R_SMULH, R_UMULH, R_SDIV, R_UDIV, R_SREM, R_UREM };

typedef enum {
    RP_ADDRESS, RP_CALL, RP_JUMP, RP_TEST
} RPatchKind;

typedef struct {
    size_t at, removed;
    union {
        Label *target;
        size_t data;
    };
    uint8_t width, original, kind, condition, a, b;
} RPatch;

typedef struct Risc {
    Program *program;
    Buffer code, data, patches;
    Label writer, wide_writer, exit, decimal, real, failed, product, report_decimal, report_real, real_text, real_core;
    OutcomeRow outcomes;
    Label search[2];
    Label heap_alloc, heap_release, heap_join, heap_extend, heap_dup, heap_reserve, heap_decimal, heap_widen, heap_narrow, list_print[4][4], list_sort[2][4];
    Label table_find[6], table_rebuild[6], table_put[6], table_remove[6], table_copy[6], table_equal[6];
    Label table_release[6], table_print[4][7];
    Label items_dup, items_release, items_print, items_join, items_split, items_order, items_search, items_equal;
    Label items_sort, table_collect[5], text_reverse[3], text_case, unicode_case[2], text_repeat, rows_dup, rows_release;
    Label *landing;
    struct RFunction *functions;
    struct RFailure *failures;
    size_t startup_end, helper_start, globals_at, depth_at, depth_end, heap_at;
    bool arm, aligned, writes, prints, prints_real, formats_real, guard, recover, powers, scales;
    bool searches[2], prints_wide, reports, reports_real, text_outcomes, heap, widens, narrows, tables[6], list_prints[4][4], list_sorts[2][4], table_prints[4][7];
    bool items, items_prints, items_joins, items_splits, items_orders, collects[5], reverses[3], cases, unicode_cases[2], repeats, text_rows;
} Risc;

static inline void r_word(Risc *e, uint32_t word) {
    append(&e->code, &word, sizeof(word));
}

static inline Label *r_label(void) {
    return allocate(sizeof(Label));
}

static inline unsigned r_physical(Risc *e, RRegister reg) {
    static const uint8_t arm[] = {
        0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 31, 30, 31, 8, 16
    };
    static const uint8_t rv[] = {
        10, 11, 12, 13, 14, 15, 16, 17, 5, 6, 7, 28, 29, 30, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 2, 1, 0, 17, 31
    };
    return e->arm ? arm[reg] : rv[reg];
}

static inline unsigned r_arm_condition(RCondition condition) {
    static const uint8_t codes[] = {0, 1, 3, 2, 11, 10, 6};
    return codes[condition];
}

void r_bind(Risc *e, Label *label);
void r_branch(Risc *e, RCondition condition, RRegister lhs, RRegister rhs, Label *target);
void r_jump(Risc *e, Label *target);
void r_call(Risc *e, Label *target);
void r_address(Risc *e, RRegister dst, size_t data);
void r_global(Risc *e, RRegister dst, size_t offset);
void r_load(Risc *e, RRegister dst, uint64_t value);
void r_move(Risc *e, RRegister dst, RRegister src);
void r_binary(Risc *e, unsigned op, RRegister dst, RRegister a, RRegister b);
void r_checked(Risc *e, Operator op, RRegister dst, RRegister a, RRegister b, bool uns, Label *failure);
void r_step(Risc *e, RRegister dst, RRegister src, int delta);
void r_shift(Risc *e, unsigned op, RRegister dst, RRegister src, unsigned n);
void r_extend(Risc *e, RRegister dst, RRegister src, unsigned bits, bool uns);
void r_set(Risc *e, RCondition condition, RRegister dst, RRegister a, RRegister b);
void r_memory(Risc *e, bool load, unsigned bytes, RRegister value, RRegister base, unsigned offset);
void r_neon(Risc *e, RNeon op, unsigned dst, unsigned x, unsigned y);
void r_arm_clz(Risc *e, RRegister dst, RRegister src, bool reverse);
void r_msub(Risc *e, RRegister dst, RRegister x, RRegister y, RRegister z);
void r_syscall(Risc *e, unsigned number);
void r_return(Risc *e);
Buffer r_image(Risc *e, size_t entry);

#endif
