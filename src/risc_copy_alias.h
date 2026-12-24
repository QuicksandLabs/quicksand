#ifndef QS_RISC_COPY_ALIAS_H
#define QS_RISC_COPY_ALIAS_H

#include <stdbool.h>

/* A scalar/span root can be reused only if its storage is never assigned
 * another value. The frontend proves initialization; the backend checks
 * every possible write and every backward edge before choosing a home. */
static inline bool risc_immutable_root(unsigned writes, bool formal, int definition,
                                       int copy, int rewind) {
    return writes == 1 && (formal || (definition > 0 && definition < copy && rewind < definition));
}

#endif
