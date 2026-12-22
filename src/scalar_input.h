#ifndef QS_SCALAR_INPUT_H
#define QS_SCALAR_INPUT_H

#include "types.h"

typedef struct {
    unsigned char data[INPUT_BYTES];
    unsigned begin, end;
    bool discard;
} ScalarInput;

typedef struct {
    uint64_t bits;
    Reason reason;
} ScalarNumber;

_Static_assert(sizeof(ScalarNumber) == 16 && offsetof(ScalarNumber, reason) == 8, "typed scalar result registers");

#endif
