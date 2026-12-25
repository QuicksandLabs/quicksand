#ifndef QS_ROW_LAYOUT_H
#define QS_ROW_LAYOUT_H

#include "types.h"
#include "heap_layout.h"

typedef struct {
    uint32_t offset;
    uint16_t width, first, slots, alignment;
} RowColumn;

typedef struct {
    Type type;
    uint16_t column, offset;
    uint32_t shape;
} RowLeaf;

typedef struct {
    uint32_t block, pitch;
    uint16_t count, slots, quantum, managed;
    uint32_t inline_bytes;
    RowColumn columns[];
} RowLayout;

enum { ROW_LAST = 1 << 14, ROW_COLUMN = 1 << 16, ROW_CAPACITY_OFFSET = sizeof(uint32_t) };
enum { ROW_DEFAULT, ROW_AOS, ROW_SOA, ROW_SIMD, ROW_LINE, ROW_BLOCK };

/* These bits belong exclusively to immutable native row-layout metadata.
 * No instance, row or cell contains an ownership discriminator. */
#define NATIVE_ROW_HEADER_OWNER UINT32_C(0x80000000)
#define NATIVE_ROW_HEADER_WIDE UINT32_C(0x40000000)
#define NATIVE_ROW_HEADER_LITERAL_MASK UINT32_C(0x3fffffff)

/* A nested header list is a native two-word child packet at each row.
 * Its immutable physical descriptor can select a single exceptional
 * child position with a different homogeneous header cleanup layout. */
#define NATIVE_ROW_CHILD_HEADER UINT32_C(0x20000000)
#define NATIVE_ROW_CHILD_SELF UINT32_C(0x10000000)
enum { NATIVE_CHILD_HEADER_STATIC=1, NATIVE_CHILD_HEADER_OWNED=2, NATIVE_CHILD_HEADER_PATTERN_BASE=8 };
static inline unsigned nested_header_default_mode(uint32_t shape) { return shape&255u; }
static inline unsigned nested_header_special_mode(uint32_t shape) { return (shape>>8)&255u; }
static inline unsigned nested_header_special_position(uint32_t shape) { return (shape>>16)&255u; }
static inline unsigned nested_header_mode_at(uint32_t shape,size_t index) {
    unsigned special=nested_header_special_position(shape);
    return special && index==special-1 ? nested_header_special_mode(shape) : nested_header_default_mode(shape);
}


static inline size_t row_layout_size(unsigned count, unsigned slots) {
    return sizeof(RowLayout) + count * sizeof(RowColumn) + slots * sizeof(RowLeaf);
}

static inline const RowLeaf *row_leaves(const RowLayout *layout) {
    return (const RowLeaf *)(const void *)(layout->columns + layout->count);
}

static inline bool native_nested_header_layout(const RowLayout *layout) {
    return layout && layout->count==1 && layout->slots==1 &&
        (row_leaves(layout)[0].shape & NATIVE_ROW_CHILD_HEADER);
}

static inline bool native_recursive_row_layout(const RowLayout *layout) {
    if (!layout) return false;
    const RowLeaf *leaves=row_leaves(layout);
    for (unsigned j=0;j<layout->slots;++j)
        if (leaves[j].shape&NATIVE_ROW_CHILD_SELF) return true;
    return false;
}

static inline unsigned native_row_packet_words(const RowLayout *layout,unsigned first,unsigned count) {
    const RowLeaf *leaves=row_leaves(layout);
    unsigned words=count;
    for (unsigned j=0;j<count;++j) words+=(leaves[first+j].shape&NATIVE_ROW_CHILD_SELF)!=0;
    return words;
}

static inline bool native_row_owns_headers(const RowLayout *layout) {
    if (!layout) return false;
    const RowLeaf *leaves=row_leaves(layout);
    for (unsigned j=0;j<layout->slots;++j)
        if (leaves[j].shape & NATIVE_ROW_HEADER_OWNER) return true;
    return false;
}

/* Convert a validated logical row layout to a physically packed native
 * header layout. The caller proves header origins and selects destruction;
 * this function changes only static layout metadata, not runtime rows. */
static inline bool native_row_repack(RowLayout *layout,Type self) {
    RowLeaf *leaves=(RowLeaf *)(void *)(layout->columns+layout->count);
    if (!layout->count || !layout->slots || layout->inline_bytes || !layout->managed) return false;
    unsigned managed=0, align=1;
    size_t offset=0, span=layout->block ? layout->block : 1;
    for (unsigned j=0;j<layout->count;++j) {
        RowColumn *column=layout->columns+j;
        if (!column->width || !column->slots || !column->alignment ||
            (column->alignment & (column->alignment-1)) ||
            column->first>=layout->slots || column->slots>layout->slots-column->first) return false;
        for (unsigned k=0;k<column->slots;++k) {
            RowLeaf *leaf=leaves+column->first+k;
            bool child=self && list_depth(leaf->type)==1 && element(leaf->type)==self;
            if (!string(leaf->type) && !child) continue;
            if ((!child && text_view_type(leaf->type)) || column->slots!=1 || leaf->offset || leaf->shape) return false;
            leaf->type=U64;
            column->alignment=8;
            column->width=child ? 16 : 8;
            if (child) leaf->shape=NATIVE_ROW_HEADER_OWNER|NATIVE_ROW_CHILD_SELF;
            ++managed;
        }
        if (column->alignment>align) align=column->alignment;
        if (layout->block) offset=(offset+column->alignment-1)&~(size_t)(column->alignment-1);
        if (span>MAX_HEAP/column->width || offset>MAX_HEAP-span*column->width) return false;
        column->offset=(uint32_t)offset;
        offset+=span*column->width;
    }
    if (managed!=layout->managed) return false;
    if (layout->block) offset=(offset+align-1)&~(size_t)(align-1);
    if (offset>MAX_HEAP) return false;
    layout->pitch=(uint32_t)offset;
    layout->quantum=(uint16_t)align;
    layout->managed=0;
    return true;
}

static inline bool native_header_row_repack(RowLayout *layout) {
    return native_row_repack(layout,UNKNOWN);
}

static inline size_t row_payload(const RowLayout *layout, size_t capacity) {
    if (!capacity) return 0;
    if (capacity > MAX_LENGTH) return SIZE_MAX;
    size_t block = layout->block, mask = layout->quantum - 1;
    size_t units = block ? (capacity + block - 1) / block : (capacity + mask) & ~mask;
    if (units > (MAX_HEAP - MANAGED_PREFIX) / layout->pitch) return SIZE_MAX;
    return MANAGED_PREFIX + units * layout->pitch;
}

static inline size_t row_capacity(const RowLayout *layout, size_t payload) {
    if (payload < MANAGED_PREFIX) return 0;
    size_t units = (payload - MANAGED_PREFIX) / layout->pitch;
    return layout->block ? units * layout->block : units & ~(size_t)(layout->quantum - 1);
}

/* A plain, statically owned row list has no managed prefix. Its shape
 * is a compile-time constant and capacity comes from the allocator extent. */
static inline size_t plain_row_payload(const RowLayout *layout, size_t capacity) {
    if (!capacity) return 0;
    if (capacity > MAX_LENGTH) return SIZE_MAX;
    size_t block = layout->block, mask = layout->quantum - 1;
    size_t units = block ? (capacity + block - 1) / block : (capacity + mask) & ~mask;
    return units > MAX_HEAP / layout->pitch ? SIZE_MAX : units * layout->pitch;
}

static inline size_t plain_row_capacity(const RowLayout *layout, size_t payload) {
    size_t units = payload / layout->pitch;
    return layout->block ? units * layout->block : units & ~(size_t)(layout->quantum - 1);
}

static inline size_t plain_row_column(const RowLayout *layout, size_t capacity,
                                      size_t row, unsigned field) {
    const RowColumn *column = layout->columns + field;
    size_t block = layout->block;
    if (!block) return capacity * column->offset + row * column->width;
    return (row / block) * layout->pitch + column->offset + (row & (block - 1)) * column->width;
}

static inline size_t array_payload(const RowLayout *layout, Type type, size_t count) {
    if (layout) return row_payload(layout, count);
    if (string(type)) return TEXT_PREFIX + (count + 1) * text_width(type);
    size_t stride = element_bytes(element(type));
    return (stride == SLOT_SIZE ? MANAGED_PREFIX : 0) + count * stride;
}

#endif
