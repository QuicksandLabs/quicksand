#ifndef QS_THREAD_SPAN_LAYOUT_H
#define QS_THREAD_SPAN_LAYOUT_H

#include "task_layout.h"
#include "heap_layout.h"

/* A compiler-selected thread entry with one independent scalar rest
 * span carries ordinary pointer/count words. These launch-only bits
 * describe their location and native element width; they are never
 * stored in the worker or inspected by the worker's body. */
enum {
    THREAD_SPAN_FLAG = 1u << 15,
    THREAD_SPAN_COUNT_MASK = 127,
    THREAD_SPAN_INDEX_SHIFT = 7,
    THREAD_SPAN_WIDTH_SHIFT = 13
};

typedef struct { unsigned count, index, width; } ThreadSpanLayout;

static inline unsigned thread_span_launch_layout(unsigned count, unsigned index, unsigned width) {
    unsigned log = width == 8 ? 3 : width == 4 ? 2 : width == 2 ? 1 : 0;
    return THREAD_SPAN_FLAG | count | (index << THREAD_SPAN_INDEX_SHIFT) | (log << THREAD_SPAN_WIDTH_SHIFT);
}

static inline bool thread_span_launch_decode(unsigned layout, ThreadSpanLayout *out) {
    unsigned count = layout & THREAD_SPAN_COUNT_MASK;
    unsigned index = (layout >> THREAD_SPAN_INDEX_SHIFT) & 63;
    unsigned width = 1u << ((layout >> THREAD_SPAN_WIDTH_SHIFT) & 3);
    if (!(layout & THREAD_SPAN_FLAG) || count < 2 || count > TASK_MAX_WORD_CELLS + 1 ||
        index >= count - 1) return false;
    *out = (ThreadSpanLayout){count, index, width};
    return true;
}

/* A taken scalar-list parameter receives one pointer to its private
 * two-word owner home. All other argument words retain their order;
 * the second launch word of the span is replaced by that owner. */
static inline unsigned thread_span_taken_count(ThreadSpanLayout span) {
    return span.count - 1;
}

static inline unsigned thread_span_taken_source(ThreadSpanLayout span, unsigned worker_index) {
    return worker_index + (worker_index > span.index);
}

static inline bool thread_span_payload_size(size_t packet, uint64_t length, unsigned width, size_t *extra) {
    if ((width != 1 && width != 2 && width != 4 && width != 8) ||
        packet > MAX_HEAP || length > MAX_LENGTH || length > (MAX_HEAP - packet) / width) return false;
    *extra = (size_t)length * width;
    return true;
}

#endif
