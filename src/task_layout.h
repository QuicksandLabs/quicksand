#ifndef QS_TASK_LAYOUT_H
#define QS_TASK_LAYOUT_H

#include "types.h"

#define TASK_WORDS UINT32_C(0x80000000)

enum { TASK_RUNTIME_GENERIC, TASK_RUNTIME_MIXED, TASK_RUNTIME_WORDS };

static inline unsigned task_argument_count(unsigned layout) {
    return layout & UINT16_MAX;
}

static inline unsigned task_result_count(unsigned layout) {
    return (layout & ~(TASK_WORDS | TASK_STATE)) >> 16;
}

static inline size_t task_payload_bytes(unsigned arguments, unsigned results, bool words) {
    return ((size_t)arguments + results) * (words ? WHOLE_SLOT_SIZE : SLOT_SIZE);
}

static inline unsigned task_argument_layout(unsigned arguments, bool words) {
    return (unsigned)task_payload_bytes(arguments, 0, words) | (words ? TASK_WORDS : 0);
}

static inline unsigned task_argument_bytes(unsigned layout) {
    return layout & ~TASK_WORDS;
}

#endif
