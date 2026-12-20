#ifndef QS_PARALLEL_H
#define QS_PARALLEL_H

#include "types.h"

enum {
    PAR_FIRST_TOUCH = 1, PAR_ADAPTIVE = 2, PAR_DETERMINISTIC = 4, PAR_EXCLUSIVE = 8,
    PAR_REDUCE = 16, PAR_ARGUMENTS = 64, PAR_DEFAULT_GRAIN = 4096, PAR_ALIGNMENT = 64
};

static inline uint64_t parallel_plan(Type output, Type counter, unsigned flags, Operator op, unsigned grain) {
    return (uint64_t)grain << 32 | (uint64_t)op << 24 | flags << 16 | counter << 8 | output;
}

static inline unsigned parallel_flags(uint64_t plan) {
    return (plan >> 16) & 255;
}

static inline unsigned parallel_grain(uint64_t plan) {
    return (unsigned)(plan >> 32);
}

#endif
