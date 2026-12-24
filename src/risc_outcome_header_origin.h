#ifndef QS_RISC_OUTCOME_HEADER_ORIGIN_H
#define QS_RISC_OUTCOME_HEADER_ORIGIN_H

#include <stdbool.h>
#include <stdint.h>

enum { HEADER_ORIGIN = 1, OTHER_ORIGIN = 2, HEADER_NEEDED = 4 };

static inline uint8_t risc_header_join(uint8_t a, uint8_t b) {
    return a | b;
}

static inline uint8_t risc_header_ground(uint8_t origin, bool used) {
    return origin || !used ? origin : OTHER_ORIGIN;
}

static inline bool risc_header_proven(uint8_t origin) {
    return (origin & (HEADER_ORIGIN | OTHER_ORIGIN)) == HEADER_ORIGIN;
}

#endif
