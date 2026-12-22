#ifndef QS_SCALAR_ABI_H
#define QS_SCALAR_ABI_H

#include <stdbool.h>
#include <stdint.h>

enum { SYSV_GPRS = 6, SYSV_SSE = 8, ARG_SSE = 16, ARG_STACK = ARG_SSE + SYSV_SSE };

typedef struct {
    unsigned gp, fp, stack;
} ScalarCallLayout;

static inline bool scalar_arg_span(unsigned fields, unsigned *index) {
    if (*index < fields) return true;
    *index -= fields;
    return false;
}

static inline unsigned scalar_arg_place(ScalarCallLayout *layout, bool real) {
    static const uint8_t gpr[] = {7, 6, 2, 1, 8, 9};
    if (real && layout->fp < SYSV_SSE) return ARG_SSE + layout->fp++;
    if (!real && layout->gp < SYSV_GPRS) return gpr[layout->gp++];
    return ARG_STACK + layout->stack++;
}

#endif
