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

#endif
