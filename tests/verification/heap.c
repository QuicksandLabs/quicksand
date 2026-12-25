#include "heap_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);

int main(void) {
    size_t length = nondet_size_t(), width = nondet_size_t(), text = 37;
    bool fits = (width == 1 || width == 2) && length <= MAX_LENGTH &&
                length + 1 <= (width == 2 ? (SIZE_MAX - TEXT_PREFIX) / 2 : SIZE_MAX - TEXT_PREFIX);
    assert(checked_text_storage(length, width, &text) == fits);
    if (fits) {
        assert(text == TEXT_PREFIX + (length + 1) * width);
        assert(TEXT_PREFIX + length * width < text);
        assert(TEXT_PREFIX + length * width + width == text);
        // Fixed-capacity native text reserves this complete header and
        // capacity, even if the copied source has fewer code units.
        size_t source = nondet_size_t();
        if (length && source <= length) {
            assert(source * width <= length * width);
            assert(TEXT_PREFIX + source * width + width <= text);
        }
    } else assert(text == 37);
    size_t payload = nondet_size_t();
    size_t prefix = nondet_size_t() ? LOCAL_DIRECT_PREFIX : TEAM_DIRECT_PREFIX;
    size_t storage = heap_storage_bytes(payload, prefix);
    if (payload > MAX_HEAP) {
        assert(storage == SIZE_MAX);
        return 0;
    }
    size_t bytes = payload + ALLOCATION_HEADER;
    assert(storage >= bytes);
    assert(storage % ALLOCATION_ALIGNMENT == 0);
    if (bytes <= DIRECT_THRESHOLD) {
        unsigned i = class_index(bytes);
        assert(i < CLASS_COUNT);
        assert(i == 0 || class_bytes(i - 1) < bytes);
        assert(storage == class_bytes(i));
        assert(class_index(storage) == i);
        assert(storage <= DIRECT_THRESHOLD);
    } else {
        assert(storage % 4096 == 0);
        assert(storage >= bytes + prefix);
        assert(storage < bytes + prefix + 4096);
    }
    size_t pooled = payload + ALLOCATION_ALIGNMENT;
    unsigned order = pool_order(pooled);
    assert(POOL_MIN_ORDER <= order && order <= POOL_MAX_ORDER + 1);
    assert(((size_t)1 << order) >= pooled);
    assert(order == POOL_MIN_ORDER || ((size_t)1 << (order - 1)) < pooled);
    assert((order > POOL_MAX_ORDER) == (pooled > MAX_HEAP));
    if (pooled <= MAX_HEAP) {
        size_t block = (size_t)1 << order;
        uint32_t live = scoped_extent(block);
        assert((live & SCOPED_ALLOCATION) != 0);
        assert((live & ALLOCATION_PAYLOAD) == block - ALLOCATION_ALIGNMENT);
        size_t neighbor = nondet_size_t();
        if (neighbor <= MAX_HEAP) assert(!pool_buddy_free(live, neighbor));
        assert(pool_buddy_free((uint32_t)block, block));
    }
    return 0;
}
