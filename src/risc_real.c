#include "risc_frame.h"
#include "risc_float.h"
#include "native_ops.h"
#include "unit_scale.h"

static void immediate(Risc *e, unsigned reg, double value) {
    r_load(e, RR_T5, bits_real(value));
    r_to_float(e, reg, RR_T5, false);
}

static void finish(Risc *e, RFunction *f, Instruction *op, unsigned value, bool single) {
    RRegister dst = r_destination(f, op->dst, RR_T2);
    r_from_float(e, dst, value, single);
    r_write(e, f, op->dst, 0, dst);
}

static void rounded(Risc *e, unsigned value, bool nearest) {
    if (e->arm) {
        r_float(e, nearest ? RF_ROUND : RF_FLOOR, value, value, 0, 0);
        return;
    }
    Label *done = r_label(), *whole = r_label();
    r_from_float(e, RR_T4, value, false);
    r_shift(e, LEFT, RR_T2, RR_T4, 1);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, done);
    r_load(e, RR_T3, bits_real(0x1p52) << 1);
    r_branch(e, RC_AT_LEAST, RR_T2, RR_T3, done);
    r_float(e, nearest ? RF_TO_I_NEAREST : RF_TO_I_DOWN, r_physical(e, RR_T2), value, 0, 0);
    if (nearest) {
        r_branch(e, RC_NE, RR_T2, RR_ZERO, whole);
        r_load(e, RR_T3, UINT64_C(1) << 63);
        r_binary(e, BIT_AND, RR_T4, RR_T4, RR_T3);
        r_to_float(e, value, RR_T4, false);
        r_jump(e, done);
    }
    r_bind(e, whole);
    r_float(e, RF_D_FROM_I, value, r_physical(e, RR_T2), 0, 0);
    r_bind(e, done);
}

static void floating_modulo(Risc *e, unsigned x, unsigned y, RRegister a, RRegister b) {
    Label *scale = r_label(), *divide = r_label(), *next = r_label(), *done = r_label();
    Label *sign = r_label(), *end = r_label();
    unsigned step = r_temporary_float(e, 2), limit = r_temporary_float(e, 3), two = r_temporary_float(e, 4);
    r_float(e, RF_ABSOLUTE, x, x, 0, 0);
    r_float(e, RF_ABSOLUTE, step, y, 0, 0);
    r_float(e, RF_ABSOLUTE, y, y, 0, 0);
    immediate(e, two, 2.0);
    r_float(e, RF_D_DIV, limit, x, two, 0);
    r_bind(e, scale);
    r_float_compare(e, LE, RR_T2, step, limit);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, divide);
    r_float(e, RF_D_ADD, step, step, step, 0);
    r_jump(e, scale);
    r_bind(e, divide);
    r_float_compare(e, GE, RR_T2, x, step);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, next);
    r_float(e, RF_D_SUB, x, x, step, 0);
    r_bind(e, next);
    r_float_compare(e, EQ, RR_T2, step, y);
    r_branch(e, RC_NE, RR_T2, RR_ZERO, done);
    r_float(e, RF_D_DIV, step, step, two, 0);
    r_jump(e, divide);
    r_bind(e, done);
    r_from_float(e, RR_T2, x, false);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, sign);
    r_binary(e, BIT_XOR, RR_T2, a, b);
    r_branch(e, RC_GE, RR_T2, RR_ZERO, sign);
    r_float(e, RF_D_SUB, x, y, x, 0);
    r_bind(e, sign);
    r_branch(e, RC_GE, b, RR_ZERO, end);
    r_float(e, RF_NEGATE, x, x, 0, 0);
    r_bind(e, end);
}

static void floor_operation(Risc *e, Instruction *op, unsigned x, unsigned y, RRegister a,
                            RRegister b, bool single, bool modulo) {
    Label *nan = r_label(), *done = r_label();
    r_shift(e, LEFT, RR_T3, b, 1);
    if (op->reasons & (1u << P_ZERO))
        r_branch(e, RC_EQ, RR_T3, RR_ZERO, r_failure(e, op->token, P_ZERO));
    r_load(e, RR_T4, UINT64_C(0xffe0000000000000));
    r_branch(e, RC_AT_LEAST, RR_T3, RR_T4, nan);
    r_shift(e, LEFT, RR_T3, a, 1);
    r_branch(e, RC_AT_LEAST, RR_T3, RR_T4, nan);
    r_to_float(e, x, a, single && !modulo);
    r_to_float(e, y, b, single && !modulo);
    if (modulo) floating_modulo(e, x, y, a, b);
    else {
        r_float(e, single ? RF_S_DIV : RF_D_DIV, x, x, y, 0);
        if (single) r_float(e, RF_WIDEN, x, x, 0, 0);
        rounded(e, x, false);
    }
    r_jump(e, done);
    r_bind(e, nan);
    immediate(e, x, __builtin_nan(""));
    r_bind(e, done);
    if (single) r_float(e, RF_NARROW, x, x, 0, 0);
}

void r_real_math(Risc *e, RFunction *f, Instruction *op, RRegister a, RRegister b) {
    unsigned x = r_temporary_float(e, 0), y = r_temporary_float(e, 1);
    Type type = unqualified(op->imm & 255);
    Operator kind = (Operator)(op->imm >> 8);
    bool single = type == F32;
    if (integer(type) && kind == DIV) {
        if (op->reasons & (1u << P_ZERO))
            r_branch(e, RC_EQ, b, RR_ZERO, r_failure(e, op->token, P_ZERO));
        RFOperation convert = unsigned_type(type) ? RF_D_FROM_U : RF_D_FROM_I;
        r_float(e, convert, x, r_physical(e, a), 0, 0);
        r_float(e, convert, y, r_physical(e, b), 0, 0);
        r_float(e, RF_D_DIV, x, x, y, 0);
        single = width(type) <= 16;
        if (single) r_float(e, RF_NARROW, x, x, 0, 0);
    } else if (kind == FLOOR_DIV || kind == MOD) floor_operation(e, op, x, y, a, b, single, kind == MOD);
    else if (kind <= DIV) {
        r_to_float(e, x, a, single);
        r_to_float(e, y, b, single);
        RFOperation code = (RFOperation)((single ? RF_S_ADD : RF_D_ADD) + kind);
        r_float(e, code, x, x, y, 0);
    } else if (kind == NEG || kind == POS) {
        r_to_float(e, x, a, false);
        if (kind == NEG) r_float(e, RF_NEGATE, x, x, 0, 0);
        single = false;
    } else r_unsupported(e, op->token, "this floating-point operation");
    finish(e, f, op, x, single);
}

void r_real_comparison(Risc *e, RFunction *f, Instruction *op) {
    Operator kind = (Operator)((op->imm >> 8) & 255);
    unsigned x = r_temporary_float(e, 0), y = r_temporary_float(e, 1);
    r_to_float(e, x, r_read(e, f, op->a, 0, RR_T0), false);
    r_to_float(e, y, r_read(e, f, op->b, 0, RR_T1), false);
    r_float_compare(e, kind, RR_T2, x, y);
    if (op->op == IF_COMPARE) r_branch(e, RC_NE, RR_T2, RR_ZERO, op->target);
    else r_write(e, f, op->dst, 0, RR_T2);
}

static void range(Risc *e, unsigned x, double low, double high, Label *fail) {
    unsigned bound = r_temporary_float(e, 1);
    immediate(e, bound, low);
    r_float_compare(e, GE, RR_T2, x, bound);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, fail);
    immediate(e, bound, high);
    r_float_compare(e, LT, RR_T2, x, bound);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, fail);
}

static void integer_cast(Risc *e, Instruction *op, Type to, unsigned x) {
    bool wrap = (to & WRAP) != 0;
    bool uns = unsigned_type(to);
    Label *fail = op->reasons & (1u << P_CAST) ? r_failure(e, op->token, P_CAST) : NULL;
    if (fail) range(e, x, -0x1p63, !wrap && !uns ? 0x1p63 : 0x1p64, fail);
    unsigned result = r_physical(e, RR_T2);
    if (!wrap && !uns) r_float(e, RF_TO_I, result, x, 0, 0);
    else {
        Label *upper = r_label(), *end = r_label();
        unsigned bound = r_temporary_float(e, 1);
        immediate(e, bound, 0x1p63);
        r_float_compare(e, GE, RR_T2, x, bound);
        r_branch(e, RC_NE, RR_T2, RR_ZERO, upper);
        r_float(e, RF_TO_I, result, x, 0, 0);
        if (fail && !wrap) r_branch(e, RC_LT, RR_T2, RR_ZERO, fail);
        r_jump(e, end);
        r_bind(e, upper);
        r_float(e, RF_TO_U, result, x, 0, 0);
        r_bind(e, end);
    }
    if (width(to) < 64) {
        r_extend(e, RR_T3, RR_T2, width(to), uns);
        if (fail && !wrap) r_branch(e, RC_NE, RR_T3, RR_T2, fail);
        r_move(e, RR_T2, RR_T3);
    }
}

void r_real_convert(Risc *e, RFunction *f, Instruction *op) {
    Type from = unqualified(op->imm & 255), to = unqualified((Type)(op->imm >> 8));
    RRegister a = r_read(e, f, op->a, 0, RR_T0);
    unsigned x = r_temporary_float(e, 0);
    if (floating(to)) {
        bool single = to == F32;
        if (floating(from)) r_to_float(e, x, a, single);
        else if (integer(from)) {
            RFOperation code = unsigned_type(from) ? (single ? RF_S_FROM_U : RF_D_FROM_U) :
                               (single ? RF_S_FROM_I : RF_D_FROM_I);
            r_float(e, code, x, r_physical(e, a), 0, 0);
        } else r_unsupported(e, op->token, "this numeric conversion");
        finish(e, f, op, x, single);
    } else if (integer(to) && floating(from)) {
        r_to_float(e, x, a, false);
        integer_cast(e, op, to, x);
        r_write(e, f, op->dst, 0, RR_T2);
    } else r_unsupported(e, op->token, "this floating-point conversion");
}

void r_real_intrinsic(Risc *e, RFunction *f, Instruction *op, RRegister a, RRegister b) {
    unsigned x = r_temporary_float(e, 0), y = r_temporary_float(e, 1), z = r_temporary_float(e, 2);
    Intrinsic kind = (Intrinsic)(op->imm >> 8);
    bool single = unqualified(op->imm & 255) == F32;
    if (kind == ABSOLUTE_VALUE || kind == INTEGER_SQRT) single = false;
    r_to_float(e, x, a, single);
    if (kind == SQUARE_ROOT) r_float(e, single ? RF_S_SQRT : RF_D_SQRT, x, x, 0, 0);
    else if (kind == ABSOLUTE_VALUE) r_float(e, RF_ABSOLUTE, x, x, 0, 0);
    else if (kind == FUSED_MULTIPLY_ADD || kind == SOFTWARE_MULTIPLY_ADD) {
        r_to_float(e, y, b, single);
        r_to_float(e, z, r_read(e, f, op->c, 0, RR_T2), single);
        r_float(e, single ? RF_S_FMA : RF_D_FMA, x, x, y, z);
    } else if (kind == INTEGER_SQRT) {
        if (op->reasons & ABSENT_MASK) range(e, x, 0, 0x1p64, r_failure(e, op->token, R_ABSENT));
        r_float(e, RF_TO_U, r_physical(e, RR_T0), x, 0, 0);
        r_integer_root(e, op, U64, RR_T0, false);
        r_write(e, f, op->dst, 0, RR_T2);
        return;
    } else r_unsupported(e, op->token, "this floating-point intrinsic");
    finish(e, f, op, x, single);
}

void r_real_scale(Risc *e, RFunction *f, Instruction *op) {
    bool single = unqualified(op->imm & 255) == F32;
    unsigned mode = (unsigned)(op->imm >> 8);
    unsigned x = r_temporary_float(e, 0), y = r_temporary_float(e, 1), z = r_temporary_float(e, 2);
    r_to_float(e, x, r_read(e, f, op->a, 0, RR_T0), false);
    RRegister n = r_read(e, f, op->b, 0, RR_T1);
    RRegister d = r_read(e, f, op->c, 0, RR_T2);
    r_float(e, RF_D_FROM_U, y, r_physical(e, n), 0, 0);
    r_float(e, RF_D_FROM_U, z, r_physical(e, d), 0, 0);
    r_float(e, RF_D_DIV, y, y, z, 0);
    r_float(e, RF_D_MUL, x, x, y, 0);
    if (mode) rounded(e, x, mode == UNIT_ROUND);
    if (single) r_float(e, RF_NARROW, x, x, 0, 0);
    finish(e, f, op, x, single);
}
