#include "row_layout.h"
#include "direct_array_layout.h"
#include <assert.h>
#include <stdio.h>

static const size_t classes[] = {
    16, 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256,
    320, 384, 448, 512, 640, 768, 896, 1024, 1280, 1536, 1792, 2048,
    2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192, 10240, 12288, 14336, 16384,
    20480, 24576, 28672, 32752
};

static void small_allocations(void) {
    assert(sizeof(classes) / sizeof(*classes) == CLASS_COUNT);
    for (unsigned i = 0; i < CLASS_COUNT; ++i) assert(class_bytes(i) == classes[i]);
    unsigned expected = 0;
    for (size_t bytes = 1; bytes <= DIRECT_THRESHOLD; ++bytes) {
        if (bytes > classes[expected]) ++expected;
        assert(class_index(bytes) == expected);
        if (bytes >= ALLOCATION_HEADER) {
            size_t payload = bytes - ALLOCATION_HEADER;
            assert(heap_storage_bytes(payload, LOCAL_DIRECT_PREFIX) == classes[expected]);
            assert(heap_storage_bytes(payload, TEAM_DIRECT_PREFIX) == classes[expected]);
        }
    }
}

static void direct_allocation(size_t payload, size_t prefix) {
    if (payload > MAX_HEAP) {
        assert(heap_storage_bytes(payload, prefix) == SIZE_MAX);
        return;
    }
    if (payload <= DIRECT_THRESHOLD - ALLOCATION_HEADER) return;
    size_t needed = payload + ALLOCATION_HEADER + prefix;
    size_t pages = needed / 4096 + (needed % 4096 != 0);
    assert(heap_storage_bytes(payload, prefix) == pages * 4096);
}

static void check_direct_boundaries(void) {
    const size_t prefixes[] = {LOCAL_DIRECT_PREFIX, TEAM_DIRECT_PREFIX};
    for (unsigned i = 0; i < sizeof(prefixes) / sizeof(*prefixes); ++i) {
        size_t prefix = prefixes[i];
        for (size_t ceiling = DIRECT_THRESHOLD; ceiling <= (size_t)MAX_HEAP + 4096; ceiling += 4096) {
            size_t page = ((ceiling + 4095) / 4096) * 4096;
            size_t payload = page - ALLOCATION_HEADER - prefix;
            direct_allocation(payload - 1, prefix);
            direct_allocation(payload, prefix);
            direct_allocation(payload + 1, prefix);
        }
        direct_allocation(DIRECT_THRESHOLD - ALLOCATION_HEADER + 1, prefix);
        direct_allocation(MAX_HEAP, prefix);
        direct_allocation((size_t)MAX_HEAP + 1, prefix);
        direct_allocation(SIZE_MAX, prefix);
    }
}

static void check_pool_boundaries(void) {
    assert(pool_order(0) == POOL_MIN_ORDER);
    for (unsigned order = POOL_MIN_ORDER; order <= POOL_MAX_ORDER; ++order) {
        size_t power = (size_t)1 << order;
        assert(pool_order(power - 1) == order);
        assert(pool_order(power) == order);
        assert(pool_order(power + 1) == order + 1);
    }
}

static void check_rows(const RowLayout *layout) {
    size_t group = layout->block ? layout->block : layout->quantum;
    size_t group_bytes = layout->block ? layout->pitch : layout->pitch * group;
    size_t max_groups = (MAX_HEAP - MANAGED_PREFIX) / group_bytes;
    size_t max_rows = max_groups * group;
    assert(row_payload(layout, 0) == 0);
    assert(row_capacity(layout, 0) == 0);
    assert(row_capacity(layout, MANAGED_PREFIX - 1) == 0);
    for (size_t count = 1; count <= 8192; ++count) {
        size_t rounded = count / group + (count % group != 0);
        size_t budget = MANAGED_PREFIX + rounded * group_bytes;
        assert(row_payload(layout, count) == budget);
        assert(row_capacity(layout, budget) == rounded * group);
        assert(row_capacity(layout, budget - 1) == (rounded - 1) * group);
    }
    assert(row_payload(layout, max_rows) == MANAGED_PREFIX + max_groups * group_bytes);
    assert(row_payload(layout, max_rows + 1) == SIZE_MAX);
    assert(row_payload(layout, (size_t)MAX_LENGTH + 1) == SIZE_MAX);
    assert(row_payload(layout, SIZE_MAX) == SIZE_MAX);
}

static void check_direct_array_boundaries(void) {
    const size_t widths[] = {1, 2, 4, 8};
    for (unsigned i = 0; i < sizeof(widths) / sizeof(*widths); ++i) {
        size_t width = widths[i], bytes;
        for (size_t count = 1; count <= 65; ++count) {
            size_t payload = count * width;
            assert(direct_array_bytes(count, width, &bytes));
            assert(bytes == ((payload + 15) / 16) * 16 && bytes >= payload);
        }
        assert(direct_array_bytes(MAX_STACK / width, width, &bytes) && bytes == MAX_STACK);
        bytes = 0x5a;
        assert(!direct_array_bytes(MAX_STACK / width + 1, width, &bytes) && bytes == 0x5a);
        assert(!direct_array_bytes(0, width, &bytes) && bytes == 0x5a);
        assert(!direct_array_bytes(SIZE_MAX, width, &bytes) && bytes == 0x5a);
    }
    const size_t invalid[] = {0, 3, 5, 16, SIZE_MAX};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        size_t bytes = 0x5a;
        assert(!direct_array_bytes(1, invalid[i], &bytes) && bytes == 0x5a);
    }
}

int main(void) {
    check_direct_array_boundaries();
    small_allocations();
    check_direct_boundaries();
    check_pool_boundaries();
    const RowLayout quantum = {.pitch = 24, .quantum = 8};
    const RowLayout block8 = {.block = 8, .pitch = 192, .quantum = 1};
    const RowLayout block16 = {.block = 16, .pitch = 320, .quantum = 1};
    check_rows(&quantum);
    check_rows(&block8);
    check_rows(&block16);
    puts("Direct fixed array bounds, shared heap classes, direct page boundaries, pool orders and row capacities passed");
    return 0;
}
