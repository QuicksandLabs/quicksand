#include "risc_frame.h"
#include "risc_float.h"
#include "native_ops.h"

static bool candidate(RSlot *slot) {
    return slot->real && !slot->fp && !slot->reg && !slot->addressed && !slot->constant && !slot->pair;
}

void r_place_reals(Risc *e, RFunction *f) {
    static const uint8_t arm[] = {22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
    static const uint8_t rv[] = {6, 7, 28, 29, 30, 31};
    const uint8_t *temps = e->arm ? arm : rv;
    int args = f->instance->arguments;
    for (int j = 0; j < args; ++j) {
        RSlot *slot = f->slots + j + 1;
        if (f->args[j].fp && candidate(slot))
            slot->fp = (uint8_t)(r_argument_float(e, f->args[j].index) + 1);
    }
    for (Instruction *op = f->first; op && op->next; op = op->next) {
        if (op->dst <= args || op->next->op != FINISH || op->next->a != op->dst) continue;
        RSlot *slot = f->slots + op->dst;
        if (candidate(slot) && slot->uses == 2)
            slot->fp = (uint8_t)(r_argument_float(e, 0) + 1);
    }
    int n = native_body(f->instance)->slots;
    for (size_t k = 0; k < (e->arm ? sizeof(arm) : sizeof(rv)); ++k) {
        RSlot *best = NULL;
        for (int j = 1; j < n; ++j) {
            RSlot *slot = f->slots + j;
            if (candidate(slot) && (!best || slot->uses > best->uses)) best = slot;
        }
        if (!best) break;
        best->fp = temps[k] + 1;
    }
}

void r_copy_real(Risc *e, RFunction *f, int slot, unsigned dst, bool single) {
    RSlot in = f->slots[slot];
    if (in.fp) {
        unsigned src = in.fp - 1;
        if (single != (in.real == F32)) r_float(e, single ? RF_NARROW : RF_WIDEN, dst, src, 0, 0);
        else if (src != dst) r_float(e, single ? RF_S_MOVE : RF_D_MOVE, dst, src, 0, 0);
    } else r_to_float(e, dst, r_read(e, f, slot, 0, RR_T0), single);
}

static unsigned operand(Risc *e, RFunction *f, int slot, unsigned index, bool single) {
    RSlot in = f->slots[slot];
    if (in.fp && single == (in.real == F32)) return in.fp - 1;
    unsigned dst = r_temporary_float(e, index);
    r_copy_real(e, f, slot, dst, single);
    return dst;
}

bool r_direct_real(Risc *e, RFunction *f, Instruction *op) {
    RSlot out = f->slots[op->dst];
    bool single = out.real == F32;
    unsigned dst = out.fp - 1;
    unsigned kind = (unsigned)(op->imm >> 8);
    if (op->op == COPY || (op->op == CONVERT && floating(op->imm & 255)) ||
        (op->op == MATH && kind == POS)) {
        r_copy_real(e, f, op->a, dst, single);
        return true;
    }
    if (op->op == CONVERT && integer(op->imm & 255)) {
        RFOperation cast = unsigned_type(op->imm & 255) ? (single ? RF_S_FROM_U : RF_D_FROM_U) :
                           (single ? RF_S_FROM_I : RF_D_FROM_I);
        RRegister value = r_read(e, f, op->a, 0, RR_T0);
        r_float(e, cast, dst, r_physical(e, value), 0, 0);
        return true;
    }
    RFOperation code;
    unsigned count = 1;
    if (op->op == MATH && kind <= DIV) {
        code = (RFOperation)((single ? RF_S_ADD : RF_D_ADD) + kind);
        count = 2;
    } else if (op->op == MATH && kind == NEG) code = single ? RF_S_NEGATE : RF_NEGATE;
    else if (op->op == INTRINSIC && kind == SQUARE_ROOT) code = single ? RF_S_SQRT : RF_D_SQRT;
    else if (op->op == INTRINSIC && kind == ABSOLUTE_VALUE) code = single ? RF_S_ABSOLUTE : RF_ABSOLUTE;
    else if (op->op == INTRINSIC && (kind == FUSED_MULTIPLY_ADD || kind == SOFTWARE_MULTIPLY_ADD)) {
        code = single ? RF_S_FMA : RF_D_FMA;
        count = 3;
    } else return false;
    unsigned x = operand(e, f, op->a, 0, single);
    unsigned y = count >= 2 ? operand(e, f, op->b, 1, single) : 0;
    unsigned z = count >= 3 ? operand(e, f, op->c, 2, single) : 0;
    r_float(e, code, dst, x, y, z);
    return true;
}
