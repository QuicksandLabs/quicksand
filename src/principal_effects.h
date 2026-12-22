#ifndef QS_PRINCIPAL_EFFECTS_H
#define QS_PRINCIPAL_EFFECTS_H

#include <stdint.h>

static inline uint32_t principal_forward_reasons(uint32_t reasons, uint32_t handled,
                                                 uint32_t replaced, uint32_t replacement) {
    return (reasons & ~handled) | ((reasons & replaced) ? replacement : 0);
}

#endif
