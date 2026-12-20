#ifndef QS_NATIVE_OUTPUT_H
#define QS_NATIVE_OUTPUT_H

#include "compiler.h"

typedef struct Output {
    Token *token;
    Buffer bytes;
    Label resume;
    struct Output *next;
} Output;

bool static_output(Program *p, Output **head, unsigned *status);

#endif
