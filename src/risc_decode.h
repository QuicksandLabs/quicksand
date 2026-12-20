#ifndef QS_RISC_DECODE_H
#define QS_RISC_DECODE_H

#include "compiler.h"

typedef struct {
    bool branch, address;
    int64_t target;
} RInstruction;

bool risc_decode(Architecture arch, const unsigned char *image, size_t start, size_t end, size_t at,
                 RInstruction *instruction, char *text, size_t bytes);

#endif
