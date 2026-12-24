#ifndef QS_HEAP_LAYOUT_H
#define QS_HEAP_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STACK_ALLOCATION UINT32_C(0x20000000)
#define SCOPED_ALLOCATION UINT32_C(0x40000000)
#define ALLOCATION_PAYLOAD (STACK_ALLOCATION - 1)

enum {
    ALLOCATION_ALIGNMENT = 16, MANAGED_PREFIX = 16, TEXT_PREFIX = sizeof(size_t),
    CLASS_COUNT = 40, PAGE_SIZE = 65536, DIRECT_THRESHOLD = PAGE_SIZE / 2 - ALLOCATION_ALIGNMENT,
    MAX_LENGTH = INT32_MAX, MAX_HEAP = 256 << 20, ALLOCATION_HEADER = 8,
    LOCAL_DIRECT_PREFIX = 8, TEAM_DIRECT_PREFIX = 24,
#ifdef QS_THREADS
    DIRECT_PREFIX = TEAM_DIRECT_PREFIX,
#else
    DIRECT_PREFIX = LOCAL_DIRECT_PREFIX,
#endif
    POOL_MIN_ORDER = 5, POOL_MAX_ORDER = 28, REGION_HEADER = 80, RADIX_LIMIT = 1024
};

/*@ requires \valid(length);
    assigns *length;
    behavior fits:
      assumes first <= MAX_LENGTH && second <= MAX_LENGTH - first;
      ensures \result;
      ensures *length == first + second && *length <= MAX_LENGTH;
    behavior exceeds:
      assumes first > MAX_LENGTH || second > MAX_LENGTH - first;
      ensures !\result && *length == \old(*length);
    complete behaviors;
    disjoint behaviors;
*/
static inline bool checked_text_length(size_t first, size_t second, size_t *length) {
    if (first > MAX_LENGTH || second > MAX_LENGTH - first) return false;
    *length = first + second;
    return true;
}

/* One length header, the statically known unit width, and a terminator.
   Check locally when the caller has not already established these bounds. */
static inline bool checked_text_storage(size_t length, size_t width, size_t *bytes) {
    if ((width != 1 && width != 2) || length > MAX_LENGTH) return false;
    size_t units = length + 1;
    if (units > (width == 2 ? (SIZE_MAX - TEXT_PREFIX) / 2 : SIZE_MAX - TEXT_PREFIX)) return false;
    *bytes = TEXT_PREFIX + units * width;
    return true;
}

/*@ requires \valid(at);
    assigns *at;
    ensures \result ==> base != 0 && address >= base && *at == address - base &&
                         *at <= length && count <= length - *at;
    ensures !\result ==> *at == \old(*at);
*/
static inline bool checked_text_alias_offset(uintptr_t base, size_t length, uintptr_t address, size_t count, size_t *at) {
    if (!base || address < base) return false;
    uintptr_t offset = address - base;
    if (offset > length || count > length - offset) return false;
    *at = (size_t)offset;
    return true;
}

/*@ requires \valid(at);
    assigns *at;
    behavior fits:
      assumes count <= length;
      ensures \result && *at + count <= length;
      ensures starts ==> *at == 0;
      ensures !starts ==> *at + count == length;
    behavior exceeds:
      assumes count > length;
      ensures !\result && *at == \old(*at);
    complete behaviors;
    disjoint behaviors;
*/
static inline bool checked_affix_offset(size_t length, size_t count, bool starts, size_t *at) {
    if (count > length) return false;
    *at = starts ? 0 : length - count;
    return true;
}

/*@ assigns \nothing;
    ensures \result <==> used <= capacity && used + incoming <= capacity;
*/
static inline bool span_fits(size_t capacity, size_t used, size_t incoming) {
    return used <= capacity && incoming <= capacity - used;
}

static inline unsigned class_index(size_t bytes) {
    if (bytes <= 64) return (unsigned)((bytes - 1) >> 4);
    unsigned exponent = 63u - (unsigned)__builtin_clzll(bytes - 1);
    unsigned fourth = (unsigned)((bytes - 1) >> (exponent - 2)) & 3;
    return 4 + (exponent - 6) * 4 + fourth;
}

static inline unsigned class_bytes(unsigned index) {
    if (index < 4) return (index + 1) * ALLOCATION_ALIGNMENT;
    if (index == CLASS_COUNT - 1) return DIRECT_THRESHOLD;
    index -= 4;
    return (5u + index % 4) << (4 + index / 4);
}

static inline size_t heap_storage_bytes(size_t payload, size_t prefix) {
    if (payload > MAX_HEAP) return SIZE_MAX;
    size_t bytes = payload + ALLOCATION_HEADER;
    if (bytes <= DIRECT_THRESHOLD) return class_bytes(class_index(bytes));
    return (bytes + prefix + 4095) & ~(size_t)4095;
}

static inline size_t heap_block_bytes(size_t payload) {
    return heap_storage_bytes(payload, DIRECT_PREFIX);
}

static inline unsigned pool_order(size_t bytes) {
    return bytes <= (1u << POOL_MIN_ORDER) ? POOL_MIN_ORDER : 64u - (unsigned)__builtin_clzll(bytes - 1);
}

static inline uint32_t scoped_extent(size_t bytes) {
    return (uint32_t)(bytes - ALLOCATION_ALIGNMENT) | SCOPED_ALLOCATION;
}

static inline bool pool_buddy_free(uint32_t extent, size_t bytes) {
    return extent == bytes;
}

static inline size_t pool_prefix(void) {
    size_t bins = sizeof(void *) * (POOL_MAX_ORDER - POOL_MIN_ORDER + 1);
    return (REGION_HEADER + bins + ALLOCATION_ALIGNMENT - 1) & ~(size_t)(ALLOCATION_ALIGNMENT - 1);
}

#endif
