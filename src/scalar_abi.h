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

enum { SCALAR_AGGREGATE_BYTES = 16 };

static inline bool scalar_result_field(unsigned offset, unsigned bytes, unsigned index) {
    return (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8) &&
           offset < SCALAR_AGGREGATE_BYTES && bytes <= SCALAR_AGGREGATE_BYTES - offset &&
           offset % bytes == 0 && index < SCALAR_AGGREGATE_BYTES &&
           offset / 8 == (offset + bytes - 1) / 8;
}

static inline bool scalar_memory_field(unsigned bytes, unsigned slots, unsigned offset, unsigned width, unsigned index) {
    return index < slots && offset < bytes && (width == 1 || width == 2 || width == 4 || width == 8) &&
           width <= bytes - offset;
}

static inline unsigned scalar_field_shift(unsigned offset) {
    return (offset % 8) * 8;
}

static inline unsigned scalar_arg_place(ScalarCallLayout *layout, bool real) {
    static const uint8_t gpr[] = {7, 6, 2, 1, 8, 9};
    if (real && layout->fp < SYSV_SSE) return ARG_SSE + layout->fp++;
    if (!real && layout->gp < SYSV_GPRS) return gpr[layout->gp++];
    return ARG_STACK + layout->stack++;
}

#endif
