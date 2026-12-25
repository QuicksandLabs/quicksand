#ifndef QS_ARGUMENT_LAYOUT_H
#define QS_ARGUMENT_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { PACKET_SCALAR, PACKET_TEXT, PACKET_LIST } PacketLeafKind;

/* Add one flattened, statically classified leaf. Text and lists have
 * disjoint layout bits; an out-of-range or already classified managed slot must not change
 * either mask. No ownership state is encoded in the emitted packet. */
static inline bool packet_add_leaf(uint64_t *text, uint64_t *lists, unsigned slot, PacketLeafKind kind) {
    if (slot >= 64 || kind > PACKET_LIST) return false;
    uint64_t bit = UINT64_C(1) << slot;
    if ((*text | *lists) & bit) return false;
    if (kind == PACKET_TEXT) *text |= bit;
    else if (kind == PACKET_LIST) *lists |= bit;
    return true;
}

/* Native product forwarding is valid only for exactly the same leaf
 * count, word widths and statically chosen transfer modes. Neither the
 * shape nor the ownership mask is carried in the result packet. */
static inline bool same_product_packet(uint64_t text, uint64_t owned, uint64_t lists, unsigned count,
                                       uint64_t other_text, uint64_t other_owned, uint64_t other_lists,
                                       unsigned other_count) {
    if (count != other_count || !count || count > 64 || text != other_text ||
        owned != other_owned || lists != other_lists || (text & lists) || (owned & ~text)) return false;
    uint64_t valid = count == 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
    return !((text | lists) & ~valid);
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

/* Propagate either selected state through the same directed dependency
 * graph. Each node is queued at most once. ABI rejection propagates
 * false; independent native-transform consumers propagate true. */
static inline size_t propagate_argument_layout_state(ArgumentLayout *layouts, const ArgumentDependency *edges,
                                                      size_t count, size_t *queue, bool selected) {
    size_t begin = 0, end = 0;
    for (size_t j = 0; j < count; ++j)
        if (layouts[j].enabled == selected) queue[end++] = j;
    while (begin < end) {
        ArgumentLayout *layout = layouts + queue[begin++];
        for (size_t e = layout->head; e; e = edges[e].next) {
            size_t j = edges[e].dependent;
            if (layouts[j].enabled == selected) continue;
            layouts[j].enabled = selected;
            queue[end++] = j;
        }
    }
    return end;
}

static inline size_t close_argument_layouts(ArgumentLayout *layouts, const ArgumentDependency *edges,
                                            size_t count, size_t *queue) {
    return propagate_argument_layout_state(layouts,edges,count,queue,false);
}

#endif
