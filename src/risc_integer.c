#include "risc_frame.h"
#include "risc_float.h"
#include "listing.h"
#include "native_ops.h"
#include "numeric.h"
#include "unit_scale.h"

static void unsigned_remainder(Risc *e, RRegister dst, RRegister x, RRegister y, RRegister scratch) {
    if (e->arm) {
        r_binary(e, R_UDIV, scratch, x, y);
        r_msub(e, dst, scratch, y, x);
    } else r_binary(e, R_UREM, dst, x, y);
}

static void absolute(Risc *e, RRegister dst, RRegister value) {
    r_shift(e, RIGHT, RR_T5, value, 63);
    r_binary(e, BIT_XOR, dst, value, RR_T5);
    r_binary(e, SUB, dst, dst, RR_T5);
}

static void magnitude(Risc *e, Instruction *op, Type type, RRegister a, RRegister b) {
    bool uns = unsigned_type(type);
    if (uns) r_move(e, RR_T2, a);
    else absolute(e, RR_T2, a);
    if (b != RR_ZERO) {
        Label *loop = r_label(), *done = r_label();
        if (uns) r_move(e, RR_T1, b);
        else absolute(e, RR_T1, b);
        r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
        r_bind(e, loop);
        unsigned_remainder(e, RR_T0, RR_T2, RR_T1, RR_T3);
        r_move(e, RR_T2, RR_T1);
        r_move(e, RR_T1, RR_T0);
        r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
        r_bind(e, done);
    }
    if (op->reasons & (1u << P_OVERFLOW)) {
        r_load(e, RR_T3, maximum(type));
        r_branch(e, RC_BELOW, RR_T3, RR_T2, r_failure(e, op->token, P_OVERFLOW));
    }
    if (!uns && (type & WRAP)) r_extend(e, RR_T2, RR_T2, width(type), false);
}

static void population(Risc *e, Type type, RRegister x) {
    unsigned bits = width(type);
    if (!unsigned_type(type) && bits < 64) {
        r_extend(e, RR_T0, x, bits, true);
        x = RR_T0;
    }
    if (e->arm) {
        unsigned temp = r_temporary_float(e, 0);
        r_float(e, RF_D_FROM_X, temp, r_physical(e, x), 0, 0);
        r_neon(e, RN_COUNT_BITS, temp, temp, 0);
        r_neon(e, RN_SUM_LOWER, temp, temp, 0);
        r_neon(e, RN_FIRST_BYTE, r_physical(e, RR_T2), temp, 0);
        return;
    }
    uint64_t mask = UINT64_MAX >> (64 - bits);
    r_load(e, RR_T3, UINT64_C(0x5555555555555555) & mask);
    r_shift(e, R_LSR, RR_T1, x, 1);
    r_binary(e, BIT_AND, RR_T1, RR_T1, RR_T3);
    r_binary(e, SUB, RR_T2, x, RR_T1);
    r_load(e, RR_T3, UINT64_C(0x3333333333333333) & mask);
    r_shift(e, R_LSR, RR_T1, RR_T2, 2);
    r_binary(e, BIT_AND, RR_T1, RR_T1, RR_T3);
    r_binary(e, BIT_AND, RR_T2, RR_T2, RR_T3);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T1);
    r_load(e, RR_T3, UINT64_C(0x0f0f0f0f0f0f0f0f) & mask);
    r_shift(e, R_LSR, RR_T1, RR_T2, 4);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T1);
    r_binary(e, BIT_AND, RR_T2, RR_T2, RR_T3);
    for (unsigned step = 8; step < bits; step *= 2) {
        r_shift(e, R_LSR, RR_T1, RR_T2, step);
        r_binary(e, ADD, RR_T2, RR_T2, RR_T1);
    }
    if (bits > 8) r_extend(e, RR_T2, RR_T2, 7, true);
}

static void zeros(Risc *e, unsigned bits, RRegister x, bool trailing) {
    if (e->arm) {
        if (bits < 64) {
            if (trailing) {
                r_load(e, RR_T1, UINT64_C(1) << bits);
                r_binary(e, BIT_OR, RR_T0, x, RR_T1);
            } else r_extend(e, RR_T0, x, bits, true);
            x = RR_T0;
        }
        r_arm_clz(e, RR_T2, x, trailing);
        if (!trailing && bits < 64) r_step(e, RR_T2, RR_T2, (int)bits - 64);
        return;
    }
    Label *done = r_label();
    r_load(e, RR_T2, bits);
    r_branch(e, RC_EQ, x, RR_ZERO, done);
    r_load(e, RR_T2, trailing ? 0 : bits - 1);
    if (trailing) r_move(e, RR_T0, x);
    else r_extend(e, RR_T0, x, bits, true);
    for (unsigned step = bits / 2; step; step /= 2) {
        Label *skip = r_label();
        r_shift(e, trailing ? LEFT : R_LSR, RR_T1, RR_T0, trailing ? 64 - step : step);
        r_branch(e, trailing ? RC_NE : RC_EQ, RR_T1, RR_ZERO, skip);
        r_step(e, RR_T2, RR_T2, trailing ? (int)step : -(int)step);
        if (trailing) r_shift(e, R_LSR, RR_T0, RR_T0, step);
        else r_move(e, RR_T0, RR_T1);
        r_bind(e, skip);
    }
    r_bind(e, done);
}

void r_integer_root(Risc *e, Instruction *op, Type type, RRegister x, bool logarithm) {
    if (op->reasons & ABSENT_MASK) {
        Label *none = r_failure(e, op->token, R_ABSENT);
        if (!unsigned_type(type)) r_branch(e, RC_LT, x, RR_ZERO, none);
        if (logarithm) r_branch(e, RC_EQ, x, RR_ZERO, none);
    }
    unsigned bits = width(type);
    Label *done = NULL;
    if (!logarithm) {
        done = r_label();
        r_move(e, RR_T4, x);
        r_load(e, RR_T2, 0);
        r_branch(e, RC_EQ, x, RR_ZERO, done);
    }
    zeros(e, bits, x, false);
    r_load(e, RR_T1, logarithm ? bits - 1 : bits + 1);
    r_binary(e, SUB, RR_T2, RR_T1, RR_T2);
    if (logarithm) return;
    r_shift(e, R_LSR, RR_T2, RR_T2, 1);
    r_load(e, RR_T1, 1);
    r_binary(e, LEFT, RR_T2, RR_T1, RR_T2);
    Label *loop = r_label();
    r_bind(e, loop);
    r_binary(e, R_UDIV, RR_T0, RR_T4, RR_T2);
    r_binary(e, ADD, RR_T1, RR_T0, RR_T2);
    r_shift(e, R_LSR, RR_T1, RR_T1, 1);
    r_branch(e, RC_AT_LEAST, RR_T1, RR_T2, done);
    r_move(e, RR_T2, RR_T1);
    r_jump(e, loop);
    r_bind(e, done);
}

void r_integer(Risc *e, Instruction *op, RRegister a, RRegister b) {
    Type type = op->imm & 255;
    Intrinsic kind = (Intrinsic)(op->imm >> 8);
    switch (kind) {
    case ABSOLUTE_VALUE: case GREATEST_DIVISOR: magnitude(e, op, type, a, b); break;
    case INTEGER_SQRT: case INTEGER_LOG2: r_integer_root(e, op, type, a, kind == INTEGER_LOG2); break;
    case BIT_COUNT: case SCALAR_BIT_COUNT: population(e, type, a); break;
    case LEADING_ZEROS: case SCALAR_LEADING_ZEROS: zeros(e, width(type), a, false); break;
    case TRAILING_ZEROS: case SCALAR_TRAILING_ZEROS: zeros(e, width(type), a, true); break;
    default: r_unsupported(e, op->token, "this integer intrinsic");
    }
}

void r_product(Risc *e) {
    Label *wide = r_label(), *loop = r_label(), *reduce = r_label(), *next = r_label();
    Label *leave = e->scales ? r_label() : NULL;
    r_bind(e, &e->product);
    r_binary(e, R_UMULH, RR_T0, RR_A0, RR_A1);
    r_binary(e, MUL, RR_T1, RR_A0, RR_A1);
    if (e->scales) {
        r_set(e, RC_AT_LEAST, RR_T5, RR_T0, RR_A2);
        r_branch(e, RC_NE, RR_T5, RR_ZERO, leave);
    }
    r_branch(e, RC_NE, RR_T0, RR_ZERO, wide);
    if (!e->arm && e->scales) r_binary(e, R_UDIV, RR_A1, RR_T1, RR_A2);
    unsigned_remainder(e, RR_A0, RR_T1, RR_A2, RR_A1);
    r_return(e);
    r_bind(e, wide);
    r_load(e, RR_T2, 64);
    r_bind(e, loop);
    r_shift(e, R_LSR, RR_T3, RR_T1, 63);
    r_shift(e, R_LSR, RR_T4, RR_T0, 63);
    r_binary(e, ADD, RR_T1, RR_T1, RR_T1);
    r_binary(e, ADD, RR_T0, RR_T0, RR_T0);
    r_binary(e, BIT_OR, RR_T0, RR_T0, RR_T3);
    r_branch(e, RC_NE, RR_T4, RR_ZERO, reduce);
    r_branch(e, RC_BELOW, RR_T0, RR_A2, next);
    r_bind(e, reduce);
    r_binary(e, SUB, RR_T0, RR_T0, RR_A2);
    if (e->scales) r_step(e, RR_T1, RR_T1, 1);
    r_bind(e, next);
    r_step(e, RR_T2, RR_T2, -1);
    r_branch(e, RC_NE, RR_T2, RR_ZERO, loop);
    r_move(e, RR_A0, RR_T0);
    if (e->scales) {
        r_move(e, RR_A1, RR_T1);
        r_bind(e, leave);
    }
    r_return(e);
    list_region(e->program, e->product.position, e->code.size, "rt_scaled_product");
}

void r_scale(Risc *e, RFunction *f, Instruction *op) {
    Type type = op->imm & 255;
    unsigned mode = (unsigned)(op->imm >> 8);
    if (mode > UNIT_ROUND || !integer(type)) fatal("invalid integer unit conversion");
    bool sign = !unsigned_type(type);
    Label *overflow = r_failure(e, op->token, P_OVERFLOW);
    r_move(e, RR_A0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_A1, r_read(e, f, op->b, 0, RR_T1));
    r_move(e, RR_A2, r_read(e, f, op->c, 0, RR_T2));
    if (sign) {
        r_set(e, RC_LT, RR_A3, RR_A0, RR_ZERO);
        absolute(e, RR_A0, RR_A0);
    }
    r_call(e, &e->product);
    r_branch(e, RC_NE, RR_T5, RR_ZERO, overflow);
    r_load(e, RR_T2, maximum(type));
    if (sign) r_binary(e, ADD, RR_T2, RR_T2, RR_A3);
    r_branch(e, RC_BELOW, RR_T2, RR_A1, overflow);
    if (mode == UNIT_EXACT) r_branch(e, RC_NE, RR_A0, RR_ZERO, overflow);
    else if (mode == UNIT_ROUND || sign) {
        Label *skip = r_label();
        if (mode == UNIT_ROUND) {
            Label *up = r_label();
            r_binary(e, SUB, RR_T0, RR_A2, RR_A0);
            r_branch(e, RC_BELOW, RR_A0, RR_T0, skip);
            r_branch(e, RC_BELOW, RR_T0, RR_A0, up);
            r_extend(e, RR_T1, RR_A1, 1, true);
            r_branch(e, RC_EQ, RR_T1, RR_ZERO, skip);
            r_bind(e, up);
        } else {
            r_branch(e, RC_EQ, RR_A3, RR_ZERO, skip);
            r_branch(e, RC_EQ, RR_A0, RR_ZERO, skip);
        }
        r_branch(e, RC_EQ, RR_T2, RR_A1, overflow);
        r_step(e, RR_A1, RR_A1, 1);
        r_bind(e, skip);
    }
    if (sign) {
        Label *positive = r_label();
        r_branch(e, RC_EQ, RR_A3, RR_ZERO, positive);
        r_binary(e, SUB, RR_A1, RR_ZERO, RR_A1);
        r_bind(e, positive);
    }
    r_write(e, f, op->dst, 0, RR_A1);
    if (f->handlers) r_success(e);
}

void r_power(Risc *e, RFunction *f, Instruction *op) {
    Type type = op->imm & 255;
    bool sign = !unsigned_type(type);
    r_move(e, RR_A0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_A4, r_read(e, f, op->b, 0, RR_T1));
    r_move(e, RR_A2, r_read(e, f, op->c, 0, RR_T2));
    if (op->reasons & (1u << P_ZERO))
        r_branch(e, RC_EQ, RR_A2, RR_ZERO, r_failure(e, op->token, P_ZERO));
    if (op->reasons & ABSENT_MASK)
        r_branch(e, RC_LT, RR_A4, RR_ZERO, r_failure(e, op->token, R_ABSENT));
    if (sign) {
        r_set(e, RC_LT, RR_A3, RR_A2, RR_ZERO);
        r_set(e, RC_LT, RR_T4, RR_A0, RR_ZERO);
        absolute(e, RR_A2, RR_A2);
        absolute(e, RR_A0, RR_A0);
    }
    unsigned_remainder(e, RR_A5, RR_A0, RR_A2, RR_T0);
    if (sign) {
        Label *positive = r_label();
        r_branch(e, RC_EQ, RR_T4, RR_ZERO, positive);
        r_branch(e, RC_EQ, RR_A5, RR_ZERO, positive);
        r_binary(e, SUB, RR_A5, RR_A2, RR_A5);
        r_bind(e, positive);
    }
    Label *loop = r_label(), *square = r_label(), *done = r_label();
    r_load(e, RR_T0, 1);
    r_set(e, RC_NE, RR_A6, RR_T0, RR_A2);
    r_branch(e, RC_EQ, RR_A4, RR_ZERO, done);
    r_bind(e, loop);
    r_extend(e, RR_T0, RR_A4, 1, true);
    r_branch(e, RC_EQ, RR_T0, RR_ZERO, square);
    r_move(e, RR_A0, RR_A6);
    r_move(e, RR_A1, RR_A5);
    r_call(e, &e->product);
    r_move(e, RR_A6, RR_A0);
    r_bind(e, square);
    r_shift(e, R_LSR, RR_A4, RR_A4, 1);
    r_branch(e, RC_EQ, RR_A4, RR_ZERO, done);
    r_move(e, RR_A0, RR_A5);
    r_move(e, RR_A1, RR_A5);
    r_call(e, &e->product);
    r_move(e, RR_A5, RR_A0);
    r_jump(e, loop);
    r_bind(e, done);
    if (sign) {
        Label *ready = r_label();
        r_branch(e, RC_EQ, RR_A3, RR_ZERO, ready);
        r_branch(e, RC_EQ, RR_A6, RR_ZERO, ready);
        r_binary(e, SUB, RR_A6, RR_A6, RR_A2);
        r_bind(e, ready);
    }
    r_write(e, f, op->dst, 0, RR_A6);
    if (f->handlers) r_success(e);
}
