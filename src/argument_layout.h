#ifndef QS_ARGUMENT_LAYOUT_H
#define QS_ARGUMENT_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline int32_t packet_stride_join(int32_t left, int32_t right) {
    if (!right) return left;
    return !left || left == right ? right : INT32_MIN;
}

static inline int32_t packet_stride_compose(int32_t source, int32_t step, int32_t limit) {
    if (!source || source == INT32_MIN || !step) return INT32_MIN;
    int64_t product = (int64_t)source * step;
    return product >= -(int64_t)limit && product <= limit ? (int32_t)product : INT32_MIN;
}

static inline uint64_t packet_span_word(uint32_t length, int32_t stride) {
    return (uint64_t)length | ((uint64_t)(uint32_t)stride << 32);
}

static inline bool packet_mask_has_range(uint64_t mask, unsigned first, unsigned count) {
    if (!first || first > 64 || !count) return false;
    unsigned available = 65u - first;
    uint64_t shifted = mask >> (first - 1);
    if (count >= available) return shifted != 0;
    return (shifted & ((UINT64_C(1) << count) - 1)) != 0;
}

static inline bool packet_writes_slot(int first, int count, int slot) {
    return first > 0 && count > 0 && slot >= first && slot - first < count;
}

typedef enum { SCALAR_DX_FIRST, SCALAR_CX_FIRST, SCALAR_SWAP } PacketScalarOrder;

// Source register numbers may include unrelated registers or a memory home.
// The two destination registers are distinct; only a source in the other
// destination creates an ordering dependency.
static inline PacketScalarOrder packet_scalar_order(unsigned dx_source, unsigned cx_source,
                                                    unsigned dx, unsigned cx) {
    if (cx_source != dx) return SCALAR_DX_FIRST;
    return dx_source == cx ? SCALAR_SWAP : SCALAR_CX_FIRST;
}

// Incoming register words must survive simultaneous placement into their
// allocated destinations. Zero means that no register home is required.
static inline PacketScalarOrder packet_register_order(unsigned first_target, unsigned second_target,
                                                      unsigned first_source, unsigned second_source) {
    if (first_target != second_source || !second_target) return SCALAR_DX_FIRST;
    return second_target == first_source ? SCALAR_SWAP : SCALAR_CX_FIRST;
}

// A register-result frame does not save the old result-pointer register.
// Preserve the normal 16-byte call alignment after the shorter save set.
static inline unsigned typed_frame_padding(unsigned saved, bool register_result) {
    return ((saved + register_result) & 1) * 8;
}

typedef struct {
    size_t dependent, next;
} ArgumentDependency;

typedef struct {
    size_t head;
    bool enabled;
} ArgumentLayout;

static inline void require_argument_layout(ArgumentLayout *layouts, ArgumentDependency *edges,
                                          size_t edge, size_t required, size_t dependent) {
    edges[edge] = (ArgumentDependency){dependent, layouts[required].head};
    layouts[required].head = edge;
}

static inline size_t close_argument_layouts(ArgumentLayout *layouts, const ArgumentDependency *edges,
                                            size_t count, size_t *queue) {
    size_t begin = 0, end = 0;
    for (size_t j = 0; j < count; ++j)
        if (!layouts[j].enabled) queue[end++] = j;
    while (begin < end) {
        ArgumentLayout *layout = layouts + queue[begin++];
        for (size_t e = layout->head; e; e = edges[e].next) {
            size_t j = edges[e].dependent;
            if (!layouts[j].enabled) continue;
            layouts[j].enabled = false;
            queue[end++] = j;
        }
    }
    return end;
}

#endif
