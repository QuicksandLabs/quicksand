#ifndef QS_RISC_FLOAT_H
#define QS_RISC_FLOAT_H

#include "risc.h"

typedef enum {
    RF_D_FROM_X, RF_X_FROM_D, RF_S_FROM_W, RF_W_FROM_S,
    RF_NARROW, RF_WIDEN, RF_D_FROM_I, RF_D_FROM_U, RF_S_FROM_I, RF_S_FROM_U,
    RF_TO_I, RF_TO_U, RF_D_ADD, RF_D_SUB, RF_D_MUL, RF_D_DIV,
    RF_S_ADD, RF_S_SUB, RF_S_MUL, RF_S_DIV, RF_D_FMA, RF_S_FMA,
    RF_D_SQRT, RF_S_SQRT, RF_NEGATE, RF_ABSOLUTE, RF_FLOOR, RF_ROUND,
    RF_TO_I_DOWN, RF_TO_I_NEAREST, RF_COMPARE, RF_EQ, RF_LT, RF_LE,
    RF_D_MOVE, RF_S_MOVE, RF_S_NEGATE, RF_S_ABSOLUTE, RF_COUNT
} RFOperation;

typedef struct {
    uint32_t arm, rv;
    const char *arm_name, *rv_name, *operands, *rounding;
} RFForm;

extern const RFForm real_instructions[RF_COUNT];

static inline bool r_repeated_fp_source(RFOperation op) {
    return op == RF_NEGATE || op == RF_ABSOLUTE || op == RF_D_MOVE || op == RF_S_MOVE ||
           op == RF_S_NEGATE || op == RF_S_ABSOLUTE;
}

static inline unsigned r_argument_float(Risc *e, unsigned index) {
    return (e->arm ? 0 : 10) + index;
}

static inline unsigned r_temporary_float(Risc *e, unsigned index) {
    return (e->arm ? 16 : 0) + index;
}

void r_float(Risc *e, RFOperation op, unsigned dst, unsigned x, unsigned y, unsigned z);
void r_float_compare(Risc *e, Operator kind, RRegister dst, unsigned x, unsigned y);

static inline void r_to_float(Risc *e, unsigned dst, RRegister src, bool single) {
    r_float(e, RF_D_FROM_X, dst, r_physical(e, src), 0, 0);
    if (single) r_float(e, RF_NARROW, dst, dst, 0, 0);
}

static inline void r_from_float(Risc *e, RRegister dst, unsigned src, bool single) {
    if (single) {
        unsigned scratch = r_temporary_float(e, 5);
        r_float(e, RF_WIDEN, scratch, src, 0, 0);
        src = scratch;
    }
    r_float(e, RF_X_FROM_D, r_physical(e, dst), src, 0, 0);
}

#endif
