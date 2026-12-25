#ifndef QS_TASK_LAYOUT_H
#define QS_TASK_LAYOUT_H

#include "types.h"

#define TASK_WORDS UINT32_C(0x80000000)
#define TASK_LAYOUT_REASON_VALUES UINT32_C(0x80000000)
#define TASK_LAYOUT_REASON_HEADERS UINT32_C(0x20000000)
#define TASK_ARGUMENT_REASON_VALUES UINT32_C(0x40000000)
#define TASK_ARGUMENT_REASON_HEADERS UINT32_C(0x20000000)

typedef enum { TASK_REASON_CODES, TASK_REASON_HEADERS, TASK_REASON_VALUES } TaskReasonLayout;

enum { TASK_MAX_WORD_CELLS = 64, THREAD_GROUP_BYTES = 3 * WHOLE_SLOT_SIZE,
       THREAD_OPTIONS_BYTES = 4 * WHOLE_SLOT_SIZE, THREAD_RESULT_ENTRY_BYTES = 2 * WHOLE_SLOT_SIZE,
       NATIVE_HEADER_ENTRY_BYTES = 4 * WHOLE_SLOT_SIZE };

typedef struct {
    const unsigned char *name;
    uint64_t name_bytes, stack, core;
} ThreadOptions;

_Static_assert(sizeof(ThreadOptions) == THREAD_OPTIONS_BYTES &&
               offsetof(ThreadOptions, name_bytes) == WHOLE_SLOT_SIZE &&
               offsetof(ThreadOptions, stack) == 2 * WHOLE_SLOT_SIZE &&
               offsetof(ThreadOptions, core) == 3 * WHOLE_SLOT_SIZE, "native thread options layout");

enum { TASK_RUNTIME_GENERIC, TASK_RUNTIME_MIXED_VALUES, TASK_RUNTIME_MIXED, TASK_RUNTIME_WORD_VALUES,
       TASK_RUNTIME_WORDS, TASK_RUNTIME_HEADERS, TASK_RUNTIME_CODES, TASK_RUNTIME_PRODUCT, TASK_RUNTIME_PRODUCT_CODES, TASK_RUNTIME_PRODUCT_HEADERS, TASK_RUNTIME_OWNED_TEXT, TASK_RUNTIME_TYPED_DROPS, TASK_RUNTIME_WORD_TYPED_DROPS, TASK_RUNTIME_NATIVE_OUTCOMES, TASK_RUNTIME_COUNT };

static inline unsigned task_argument_count(unsigned layout) {
    return layout & UINT16_MAX;
}

static inline unsigned task_result_count(unsigned layout, bool words) {
    unsigned flags = TASK_WORDS | TASK_STATE | (words ? TASK_LAYOUT_REASON_HEADERS : 0);
    return (layout & ~flags) >> 16;
}

static inline size_t task_payload_bytes(unsigned arguments, unsigned results, bool words) {
    return ((size_t)arguments + results) * (words ? WHOLE_SLOT_SIZE : SLOT_SIZE);
}

static inline unsigned task_argument_layout(unsigned arguments, bool words, TaskReasonLayout reasons) {
    return (unsigned)task_payload_bytes(arguments, 0, words) |
           (words ? TASK_WORDS : 0) | (reasons == TASK_REASON_VALUES ? TASK_ARGUMENT_REASON_VALUES :
                                      reasons == TASK_REASON_HEADERS ? TASK_ARGUMENT_REASON_HEADERS : 0);
}

static inline unsigned task_argument_bytes(unsigned layout) {
    return layout & ~(TASK_WORDS | TASK_ARGUMENT_REASON_VALUES | TASK_ARGUMENT_REASON_HEADERS);
}

static inline size_t task_reason_bytes(TaskReasonLayout reasons) {
    return reasons == TASK_REASON_VALUES ? 6 * WHOLE_SLOT_SIZE : reasons == TASK_REASON_HEADERS ? 2 * WHOLE_SLOT_SIZE : 0;
}

/* A scheduler being closed during an unwind is itself a cleanup call.
   Its drain can then await another task through a second cleanup entry after
   an earlier task failed. Charge both levels on the parent call graph. A
   separately provisioned worker begins outside the parent's cleanup frame. */
static inline size_t task_stack_reserve(bool scope_drain) {
    return TASK_RESERVE + CLEANUP_RESERVE + (scope_drain ? CLEANUP_RESERVE : 0);
}

#endif
