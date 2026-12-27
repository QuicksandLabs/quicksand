#include "risc_frame.h"
#include "native_ops.h"
#include "numeric.h"

static void normalize_checked(Risc *e, Type type, RRegister value, Label *fail) {
    unsigned bits = width(type);
    if (bits == 64) return;
    if (fail) {
        r_extend(e, RR_T5, value, bits, unsigned_type(type));
        r_branch(e, RC_NE, value, RR_T5, fail);
    } else r_extend(e, value, value, bits, unsigned_type(type));
}

void r_arithmetic(Risc *e, Type type, Operator kind, RRegister a, RRegister b,
                  RRegister dst, Label *fail) {
    bool uns = unsigned_type(type);
    unsigned bits = width(type);
    if (kind == NEG) {
        b = a;
        a = RR_ZERO;
        kind = SUB;
    }
    if (fail && bits == 64 && kind != MUL && e->arm) {
        r_checked(e, kind, dst, a, b, uns, fail);
        return;
    }
    r_binary(e, kind, dst, a, b);
    if (bits < 64) {
        normalize_checked(e, type, dst, fail);
        return;
    }
    if (!fail) return;
    if (kind == MUL) {
        r_binary(e, uns ? R_UMULH : R_SMULH, RR_T3, a, b);
        if (!uns) r_shift(e, RIGHT, RR_T4, dst, 63);
        r_branch(e, RC_NE, RR_T3, uns ? RR_ZERO : RR_T4, fail);
    } else if (uns) {
        if (kind == ADD) r_branch(e, RC_BELOW, dst, a, fail);
        else r_branch(e, RC_BELOW, a, b, fail);
    } else {
        r_set(e, RC_LT, RR_T3, kind == ADD ? dst : a, kind == ADD ? a : dst);
        r_set(e, RC_LT, RR_T4, b, RR_ZERO);
        r_branch(e, RC_NE, RR_T3, RR_T4, fail);
    }
}

static void saturation(Risc *e, Type type, Operator kind, RRegister a, RRegister b) {
    Label *limit = r_label(), *done = r_label();
    r_arithmetic(e, type, kind, a, b, RR_T2, limit);
    r_jump(e, done);
    r_bind(e, limit);
    bool uns = unsigned_type(type);
    if (uns) r_load(e, RR_T2, kind == SUB ? 0 : maximum(type));
    else {
        RRegister sign = a;
        if (kind == MUL) {
            sign = RR_T3;
            r_binary(e, BIT_XOR, sign, a, b);
        }
        r_shift(e, RIGHT, RR_T2, sign, 63);
        r_load(e, RR_T4, maximum(type));
        r_binary(e, BIT_XOR, RR_T2, RR_T2, RR_T4);
    }
    r_bind(e, done);
}

static void division(Risc *e, Instruction *op, Type type, Operator kind, RRegister a,
                     RRegister b, Label *overflow) {
    bool uns = unsigned_type(type);
    unsigned bits = width(type);
    if (op->reasons & (1u << P_ZERO))
        r_branch(e, RC_EQ, b, RR_ZERO, r_failure(e, op->token, P_ZERO));
    if (overflow && !uns && bits == 64 && kind == FLOOR_DIV) {
        Label *regular = r_label();
        r_step(e, RR_T3, b, 1);
        r_branch(e, RC_NE, RR_T3, RR_ZERO, regular);
        r_load(e, RR_T3, UINT64_C(1) << 63);
        r_branch(e, RC_EQ, a, RR_T3, overflow);
        r_bind(e, regular);
    }
    if (kind == FLOOR_DIV || e->arm) r_binary(e, uns ? R_UDIV : R_SDIV, RR_T2, a, b);
    if (uns && kind == FLOOR_DIV) return;
    RRegister rem = kind == MOD ? RR_T2 : RR_T3;
    if (e->arm) r_msub(e, rem, RR_T2, b, a);
    else r_binary(e, uns ? R_UREM : R_SREM, rem, a, b);
    if (uns) return;
    Label *done = r_label();
    r_branch(e, RC_EQ, rem, RR_ZERO, done);
    r_binary(e, BIT_XOR, RR_T4, a, b);
    r_branch(e, RC_GE, RR_T4, RR_ZERO, done);
    if (kind == MOD) r_binary(e, ADD, RR_T2, rem, b);
    else r_step(e, RR_T2, RR_T2, -1);
    r_bind(e, done);
    if (kind == FLOOR_DIV) normalize_checked(e, type, RR_T2, overflow);
}

static void shift(Risc *e, Instruction *op, Type type, Operator kind, RRegister a,
                  RRegister b, Label *overflow) {
    unsigned bits = width(type);
    unsigned right = unsigned_type(type) ? R_LSR : RIGHT;
    if (op->reasons & (1u << P_SHIFT)) {
        r_load(e, RR_T4, bits);
        r_branch(e, RC_AT_LEAST, b, RR_T4, r_failure(e, op->token, P_SHIFT));
    }
    if ((type & WRAP) && bits < 64) {
        r_extend(e, RR_T1, b, (unsigned)__builtin_ctz(bits), true);
        b = RR_T1;
    }
    if (kind == RIGHT) r_binary(e, right, RR_T2, a, b);
    else {
        r_binary(e, LEFT, RR_T2, a, b);
        normalize_checked(e, type, RR_T2, NULL);
        if (overflow) {
            r_binary(e, right, RR_T4, RR_T2, b);
            r_branch(e, RC_NE, RR_T4, a, overflow);
        }
    }
}

void r_math(Risc *e, RFunction *f, Instruction *op) {
    Type type = op->imm & 255;
    Operator kind = (Operator)(op->imm >> 8);
    RRegister a = r_read(e, f, op->a, 0, RR_T0);
    RRegister b = op->b ? r_read(e, f, op->b, 0, RR_T1) : RR_ZERO;
    if (kind == NOT) {
        r_set(e, RC_EQ, RR_T2, a, RR_ZERO);
        r_write(e, f, op->dst, 0, RR_T2);
        return;
    }
    if (floating(type) || (integer(type) && kind == DIV)) {
        r_real_math(e, f, op, a, b);
        return;
    }
    if (!integer(type)) r_unsupported(e, op->token, "this arithmetic type");
    Label *overflow = op->reasons & (1u << P_OVERFLOW) ? r_failure(e, op->token, P_OVERFLOW) : NULL;
    RRegister dst = r_destination(f, op->dst, RR_T2);
    if (kind == LEFT || kind == RIGHT) {
        shift(e, op, type, kind, a, b, overflow);
        dst = RR_T2;
    } else if (kind == FLOOR_DIV || kind == MOD) {
        division(e, op, type, kind, a, b, overflow);
        dst = RR_T2;
    } else if (kind == POS) dst = a;
    else if (kind == INVERT) {
        r_load(e, RR_T1, unsigned_type(type) ? maximum(type) : UINT64_MAX);
        r_binary(e, BIT_XOR, dst, a, RR_T1);
    } else if (kind >= BIT_AND && kind <= BIT_XOR) r_binary(e, kind, dst, a, b);
    else if (kind <= MUL || kind == NEG) {
        if (overflow && (dst == a || dst == b)) dst = RR_T2;
        r_arithmetic(e, type, kind, a, b, dst, overflow);
    } else r_unsupported(e, op->token, "this arithmetic operator");
    r_write(e, f, op->dst, 0, dst);
}

static void fixed_comparison(Risc *e, RFunction *f, Instruction *op, Operator kind) {
    RSlot left = f->slots[op->a], right = f->slots[op->b];
    Type type = r_sequence_type(left);
    Type other = r_sequence_type(right);
    Type item = element(type);
    if ((kind != EQ && kind != NE) || !other || element(other) != item ||
        (!integer(item) && unqualified(item) != BOOL))
        r_unsupported(e, op->token, "this comparison");
    unsigned width = element_bytes(item);
    Label *loop = r_label(), *differ = r_label(), *same = r_label(), *done = r_label();
    if (left.array_count) r_load(e, RR_T2, left.array_count);
    else r_move(e, RR_T2, r_length(e, f, op->a, RR_T2));
    if (right.array_count) r_load(e, RR_T3, right.array_count);
    else r_move(e, RR_T3, r_length(e, f, op->b, RR_T3));
    r_branch(e, RC_NE, RR_T2, RR_T3, differ);
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_read(e, f, op->b, 0, RR_T1));
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, same);
    r_bind(e, loop);
    r_memory(e, true, width, RR_T3, RR_T0, 0);
    r_memory(e, true, width, RR_T4, RR_T1, 0);
    r_branch(e, RC_NE, RR_T3, RR_T4, differ);
    r_step(e, RR_T0, RR_T0, (int)width);
    r_step(e, RR_T1, RR_T1, (int)width);
    r_step(e, RR_T2, RR_T2, -1);
    r_branch(e, RC_NE, RR_T2, RR_ZERO, loop);
    r_bind(e, same);
    if (op->op == IF_COMPARE) {
        if (kind == EQ) r_jump(e, op->target);
        else r_jump(e, done);
        r_bind(e, differ);
        if (kind == NE) r_jump(e, op->target);
        r_bind(e, done);
        return;
    }
    RRegister dst = r_destination(f, op->dst, RR_T2);
    r_load(e, dst, kind == EQ);
    r_jump(e, done);
    r_bind(e, differ);
    r_load(e, dst, kind == NE);
    r_bind(e, done);
    r_write(e, f, op->dst, 0, dst);
}

static void sequence_contains(Risc *e, RFunction *f, Instruction *op) {
    RSlot list = f->slots[op->b];
    Type item = element(r_sequence_type(list));
    if (!integer(item) && unqualified(item) != BOOL) r_unsupported(e, op->token, "this comparison");
    unsigned width = element_bytes(item);
    bool uns = unsigned_type(item) || unqualified(item) == BOOL;
    Label *loop = r_label(), *found = r_label(), *missing = r_label(), *done = r_label();
    r_move(e, RR_T4, r_read(e, f, op->a, 0, RR_T4));
    r_move(e, RR_T0, r_read(e, f, op->b, 0, RR_T0));
    if (list.array_count) r_load(e, RR_T1, list.array_count);
    else r_move(e, RR_T1, r_length(e, f, op->b, RR_T1));
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, missing);
    r_bind(e, loop);
    r_memory(e, true, width, RR_T3, RR_T0, 0);
    if (!uns && width < 8) r_extend(e, RR_T3, RR_T3, width * 8, false);
    r_branch(e, RC_EQ, RR_T3, RR_T4, found);
    r_step(e, RR_T0, RR_T0, (int)width);
    r_step(e, RR_T1, RR_T1, -1);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    if (op->op == IF_COMPARE) {
        r_bind(e, missing);
        r_jump(e, done);
        r_bind(e, found);
        r_jump(e, op->target);
        r_bind(e, done);
        return;
    }
    RRegister dst = r_destination(f, op->dst, RR_T2);
    r_bind(e, missing);
    r_load(e, dst, 0);
    r_jump(e, done);
    r_bind(e, found);
    r_load(e, dst, 1);
    r_bind(e, done);
    r_write(e, f, op->dst, 0, dst);
}

void r_comparison(Risc *e, RFunction *f, Instruction *op) {
    Type type = op->imm & 255;
    if (r_heap_items_compare(e, f, op)) return;
    if ((Operator)((op->imm >> 8) & 255) == CONTAINS && op->b > 0 && r_scalar_sequence(f->slots[op->b])) {
        sequence_contains(e, f, op);
        return;
    }
    if (r_scalar_sequence(f->slots[op->a])) {
        fixed_comparison(e, f, op, (Operator)((op->imm >> 8) & 255));
        return;
    }
    if (string(type)) {
        r_text_compare(e, f, op);
        return;
    }
    if (floating(type)) {
        r_real_comparison(e, f, op);
        return;
    }
    Operator kind = (Operator)((op->imm >> 8) & 255);
    if ((!integer(type) && unqualified(type) != BOOL) || kind < EQ || kind > GE)
        r_unsupported(e, op->token, "this comparison");
    bool reverse = kind == GT || kind == LE;
    RRegister a = r_read(e, f, reverse ? op->b : op->a, 0, RR_T0);
    RRegister b = r_read(e, f, reverse ? op->a : op->b, 0, RR_T1);
    RCondition condition = kind == EQ ? RC_EQ : kind == NE ? RC_NE :
                           (kind == LT || kind == GT) ? (unsigned_type(type) ? RC_BELOW : RC_LT) :
                           (unsigned_type(type) ? RC_AT_LEAST : RC_GE);
    if (op->op == IF_COMPARE) r_branch(e, condition, a, b, op->target);
    else {
        RRegister dst = r_destination(f, op->dst, RR_T2);
        r_set(e, condition, dst, a, b);
        r_write(e, f, op->dst, 0, dst);
    }
}

void r_convert(Risc *e, RFunction *f, Instruction *op) {
    Type from = op->imm & 255, to = (Type)(op->imm >> 8);
    if (floating(from) || floating(to)) {
        r_real_convert(e, f, op);
        return;
    }
    if (!integer(from) || !integer(to)) r_unsupported(e, op->token, "this conversion");
    RRegister a = r_read(e, f, op->a, 0, RR_T0);
    Label *fail = op->reasons & (1u << P_CAST) ? r_failure(e, op->token, P_CAST) : NULL;
    if (fail && unsigned_type(from) != unsigned_type(to)) r_branch(e, RC_LT, a, RR_ZERO, fail);
    if (width(to) < 64) {
        r_extend(e, RR_T2, a, width(to), unsigned_type(to));
        if (fail && !(to & WRAP)) r_branch(e, RC_NE, RR_T2, a, fail);
        a = RR_T2;
    }
    r_write(e, f, op->dst, 0, a);
}

void r_intrinsic(Risc *e, RFunction *f, Instruction *op) {
    Type type = op->imm & 255;
    Intrinsic kind = (Intrinsic)(op->imm >> 8);
    RRegister a = r_read(e, f, op->a, 0, RR_T0);
    RRegister b = op->b ? r_read(e, f, op->b, 0, RR_T1) : RR_ZERO;
    if (kind == SELECT_VALUE) {
        Label *no = r_label(), *done = r_label();
        r_branch(e, RC_EQ, a, RR_ZERO, no);
        r_move(e, RR_T2, b);
        r_jump(e, done);
        r_bind(e, no);
        r_move(e, RR_T2, r_read(e, f, op->c, 0, RR_T3));
        r_bind(e, done);
    } else if (floating(type)) {
        r_real_intrinsic(e, f, op, a, b);
        return;
    } else if (!integer(type)) r_unsupported(e, op->token, "this intrinsic");
    else if (kind == MULTIPLY_HIGH) {
        bool uns = unsigned_type(type);
        if (width(type) == 64) r_binary(e, uns ? R_UMULH : R_SMULH, RR_T2, a, b);
        else {
            r_binary(e, MUL, RR_T2, a, b);
            r_shift(e, uns ? R_LSR : RIGHT, RR_T2, RR_T2, width(type));
        }
    } else if (kind >= CHECKED_ADD && kind <= CHECKED_MUL) {
        Label *fail = op->reasons & ABSENT_MASK ? r_failure(e, op->token, R_ABSENT) : NULL;
        r_arithmetic(e, type, (Operator)(kind - CHECKED_ADD), a, b, RR_T2, fail);
    } else if (kind >= SATURATING_ADD && kind <= SATURATING_MUL)
        saturation(e, type, (Operator)(kind - SATURATING_ADD), a, b);
    else r_integer(e, op, a, b);
    r_write(e, f, op->dst, 0, RR_T2);
}
