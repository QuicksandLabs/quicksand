#ifndef QS_TIME_UNITS_H
#define QS_TIME_UNITS_H

#include "compiler.h"

static inline uint64_t duration_unit(Token *t) {
    return is(t, "ns") ? 1 : is(t, "us") ? 1000 : is(t, "ms") ? 1000000 :
           is(t, "s") ? 1000000000 : is(t, "min") ? UINT64_C(60000000000) :
           is(t, "h") ? UINT64_C(3600000000000) : is(t, "d") ? UINT64_C(86400000000000) : 0;
}

#endif
