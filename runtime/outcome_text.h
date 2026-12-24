#ifndef QS_OUTCOME_TEXT_H
#define QS_OUTCOME_TEXT_H

#include "runtime.h"
#include "outcome_layout.h"

static inline unsigned char *outcome_cell(const unsigned char *payload, unsigned cell) {
    unsigned char *storage;
    __builtin_memcpy(&storage, payload + cell * OUTCOME_CELL, sizeof(storage));
    return storage;
}

void rt_outcome_release(uint64_t *status);

static inline void release_outcome_cells(const unsigned char *payload, uint64_t owned) {
    for (; owned; owned &= owned - 1)
        release((Value){.owner = whole_text_owner(outcome_cell(payload, (unsigned)__builtin_ctzll(owned)))});
}

#endif
