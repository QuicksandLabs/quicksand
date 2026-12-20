#include "risc_float.h"

const RFForm real_instructions[RF_COUNT] = {
    [RF_D_FROM_X] = {0x9e670000, 0xf2000053, "fmov", "fmv.d.x", "dx", NULL},
    [RF_X_FROM_D] = {0x9e660000, 0xe2000053, "fmov", "fmv.x.d", "xd", NULL},
    [RF_S_FROM_W] = {0x1e270000, 0xf0000053, "fmov", "fmv.w.x", "sw", NULL},
    [RF_W_FROM_S] = {0x1e260000, 0xe0000053, "fmov", "fmv.x.w", "ws", NULL},
    [RF_NARROW] = {0x1e624000, 0x40100053, "fcvt", "fcvt.s.d", "sd", "rne"},
    [RF_WIDEN] = {0x1e22c000, 0x42000053, "fcvt", "fcvt.d.s", "ds", NULL},
    [RF_D_FROM_I] = {0x9e620000, 0xd2200053, "scvtf", "fcvt.d.l", "dx", "rne"},
    [RF_D_FROM_U] = {0x9e630000, 0xd2300053, "ucvtf", "fcvt.d.lu", "dx", "rne"},
    [RF_S_FROM_I] = {0x9e220000, 0xd0200053, "scvtf", "fcvt.s.l", "sx", "rne"},
    [RF_S_FROM_U] = {0x9e230000, 0xd0300053, "ucvtf", "fcvt.s.lu", "sx", "rne"},
    [RF_TO_I] = {0x9e780000, 0xc2201053, "fcvtzs", "fcvt.l.d", "xd", "rtz"},
    [RF_TO_U] = {0x9e790000, 0xc2301053, "fcvtzu", "fcvt.lu.d", "xd", "rtz"},
    [RF_D_ADD] = {0x1e602800, 0x02000053, "fadd", "fadd.d", "ddd", "rne"},
    [RF_D_SUB] = {0x1e603800, 0x0a000053, "fsub", "fsub.d", "ddd", "rne"},
    [RF_D_MUL] = {0x1e600800, 0x12000053, "fmul", "fmul.d", "ddd", "rne"},
    [RF_D_DIV] = {0x1e601800, 0x1a000053, "fdiv", "fdiv.d", "ddd", "rne"},
    [RF_S_ADD] = {0x1e202800, 0x00000053, "fadd", "fadd.s", "sss", "rne"},
    [RF_S_SUB] = {0x1e203800, 0x08000053, "fsub", "fsub.s", "sss", "rne"},
    [RF_S_MUL] = {0x1e200800, 0x10000053, "fmul", "fmul.s", "sss", "rne"},
    [RF_S_DIV] = {0x1e201800, 0x18000053, "fdiv", "fdiv.s", "sss", "rne"},
    [RF_D_FMA] = {0x1f400000, 0x02000043, "fmadd", "fmadd.d", "dddd", "rne"},
    [RF_S_FMA] = {0x1f000000, 0x00000043, "fmadd", "fmadd.s", "ssss", "rne"},
    [RF_D_SQRT] = {0x1e61c000, 0x5a000053, "fsqrt", "fsqrt.d", "dd", "rne"},
    [RF_S_SQRT] = {0x1e21c000, 0x58000053, "fsqrt", "fsqrt.s", "ss", "rne"},
    [RF_NEGATE] = {0x1e614000, 0x22001053, "fneg", "fneg.d", "dd", NULL},
    [RF_ABSOLUTE] = {0x1e60c000, 0x22002053, "fabs", "fabs.d", "dd", NULL},
    [RF_FLOOR] = {0x1e654000, 0, "frintm", NULL, "dd", NULL},
    [RF_ROUND] = {0x1e644000, 0, "frintn", NULL, "dd", NULL},
    [RF_TO_I_DOWN] = {0, 0xc2202053, NULL, "fcvt.l.d", "xd", "rdn"},
    [RF_TO_I_NEAREST] = {0, 0xc2200053, NULL, "fcvt.l.d", "xd", "rne"},
    [RF_COMPARE] = {0x1e602000, 0, "fcmp", NULL, "-dd", NULL},
    [RF_EQ] = {0, 0xa2002053, NULL, "feq.d", "xdd", NULL},
    [RF_LT] = {0, 0xa2001053, NULL, "flt.d", "xdd", NULL},
    [RF_LE] = {0, 0xa2000053, NULL, "fle.d", "xdd", NULL},
    [RF_D_MOVE] = {0x1e604000, 0x22000053, "fmov", "fmv.d", "dd", NULL},
    [RF_S_MOVE] = {0x1e204000, 0x20000053, "fmov", "fmv.s", "ss", NULL},
    [RF_S_NEGATE] = {0x1e214000, 0x20001053, "fneg", "fneg.s", "ss", NULL},
    [RF_S_ABSOLUTE] = {0x1e20c000, 0x20002053, "fabs", "fabs.s", "ss", NULL}
};

void r_float(Risc *e, RFOperation op, unsigned dst, unsigned x, unsigned y, unsigned z) {
    if ((unsigned)op >= RF_COUNT || (dst | x | y | z) >= 32) fatal("invalid floating-point instruction");
    const RFForm *form = real_instructions + op;
    uint32_t code = e->arm ? form->arm : form->rv;
    size_t n = strlen(form->operands);
    if (!code || (n < 3 && y) || (n < 4 && z) || (op == RF_COMPARE && dst))
        fatal("invalid floating-point operands");
    if (e->arm) r_word(e, code | dst | (x << 5) | (y << 16) | (z << 10));
    else {
        if (r_repeated_fp_source(op)) y = x;
        r_word(e, code | (dst << 7) | (x << 15) | (y << 20) | (z << 27));
    }
}
