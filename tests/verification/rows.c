#include "row_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);

int main(void) {
    size_t rows = nondet_size_t();
    const RowLayout layout = nondet_size_t()
        ? (RowLayout){.pitch = 24, .quantum = 8}
        : (RowLayout){.block = 16, .pitch = 320, .quantum = 1};
    size_t group = layout.block ? layout.block : layout.quantum;
    size_t payload = row_payload(&layout, rows);
    if (rows > MAX_LENGTH) {
        assert(payload == SIZE_MAX);
    } else if (!rows) {
        assert(!payload);
    } else if (payload != SIZE_MAX) {
        assert(payload >= MANAGED_PREFIX && payload <= MAX_HEAP);
        size_t count = row_capacity(&layout, payload);
        assert(count >= rows && count - rows < group);
        assert(row_capacity(&layout, payload - 1) < rows);
        assert(row_payload(&layout, count) == payload);
    }
    size_t budget = nondet_size_t();
    if (budget <= MAX_HEAP) {
        size_t fits = row_capacity(&layout, budget);
        assert(!fits || row_payload(&layout, fits) <= budget);
        assert(row_payload(&layout, fits + 1) > budget);
    }
    size_t plain = plain_row_payload(&layout, rows);
    if (rows > MAX_LENGTH) assert(plain == SIZE_MAX);
    else if (!rows) assert(!plain);
    else if (plain != SIZE_MAX) {
        assert(plain <= MAX_HEAP);
        size_t count = plain_row_capacity(&layout, plain);
        assert(count >= rows && count - rows < group);
        assert(plain_row_capacity(&layout, plain - 1) < rows);
        assert(plain_row_payload(&layout, count) == plain);
    }
    if (budget <= MAX_HEAP) {
        size_t fits = plain_row_capacity(&layout, budget);
        assert(!fits || plain_row_payload(&layout, fits) <= budget);
        assert(plain_row_payload(&layout, fits + 1) > budget);
    }
    return 0;
}
