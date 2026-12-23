#ifndef QS_COPY_SNAPSHOT_H
#define QS_COPY_SNAPSHOT_H

#include <stdbool.h>
#include <stdint.h>

static inline bool copy_argument_snapshot(bool plain, uint32_t shape, int index, int last_default) {
    return !plain || shape || index < last_default;
}

#endif
