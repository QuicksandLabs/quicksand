#ifndef QS_RISC_PACKET_H
#define QS_RISC_PACKET_H

#include <stdbool.h>

typedef struct { unsigned gp, fp, stack; } RiscPacket;
typedef struct { unsigned index; bool fp; } RiscArgumentLocation;

/* Native direct calls lay out each flattened scalar or pointer/count leaf.
 * FP argument registers are separate. AArch64 spills a two-word leaf as a
 * unit when only x7 remains; RV64 may use a7 plus the first stack word. */
static inline RiscArgumentLocation risc_argument_location(RiscPacket *p, bool arm, bool real, bool pair) {
    if (real && p->fp < 8) return (RiscArgumentLocation){p->fp++, true};
    if (real && arm) return (RiscArgumentLocation){8 + p->stack++, false};
    if (arm && p->gp == 7 && pair) ++p->gp;
    if (p->gp < 8) {
        unsigned index = p->gp;
        p->gp += 1 + pair;
        if (p->gp > 8) ++p->stack;
        return (RiscArgumentLocation){index, false};
    }
    unsigned index = 8 + p->stack;
    p->stack += 1 + pair;
    return (RiscArgumentLocation){index, false};
}

#endif
