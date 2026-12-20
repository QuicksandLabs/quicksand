#ifndef QS_FOREIGN_H
#define QS_FOREIGN_H

#include "types.h"

enum { FOREIGN_NONE, FOREIGN_REAL, FOREIGN_INTEGER };
enum { FOREIGN_GP = 6, FOREIGN_FP = 8, FOREIGN_STACK = FOREIGN_GP + FOREIGN_FP };
enum { FOREIGN_READ, FOREIGN_SOURCE, FOREIGN_WRITE, FOREIGN_UPDATE };

static inline unsigned foreign_reserve(const Type *args, int count, Type (*storage)(Type)) {
    unsigned gp = 0, fp = 0;
    for (int j = 0; j < count; ++j) {
        if (floating(storage(args[j]))) ++fp;
        else ++gp;
    }
    unsigned words = gp > FOREIGN_GP ? gp - FOREIGN_GP : 0;
    if (fp > FOREIGN_FP) words += fp - FOREIGN_FP;
    return 8 + ((words * 8 + 15) & ~15u);
}

typedef struct {
    uint16_t word, size;
    uint8_t alignment;
    uint8_t access;
} ForeignBuffer;

typedef struct {
    uint16_t word, offset;
    uint8_t type;
    bool indirect;
} ForeignField;

typedef struct {
    uint16_t arguments, results, pointers, wrong_thread;
    uint32_t line;
    uint8_t outcomes, payload;
    bool split, memory, checked;
    uint8_t order[R_COUNT];
    ForeignBuffer buffers[];
} ForeignPlan;

static inline const ForeignField *foreign_fields(const ForeignPlan *plan) {
    return (const ForeignField *)(const void *)(plan->buffers + plan->pointers);
}

typedef struct {
    uint32_t original, standard;
    uint64_t result[2], words[FOREIGN_STACK];
} ForeignFrame;

typedef struct ForeignExport {
    ForeignPlan *plan;
    unsigned bytes, reserve;
    uint8_t gp, fp, result[2];
    bool floating, inplace, scalar;
} ForeignExport;

_Static_assert(sizeof(ForeignFrame) % 16 == 8, "host call alignment");
_Static_assert(_Alignof(ForeignBuffer) == _Alignof(ForeignField), "host argument alignment");

#endif
