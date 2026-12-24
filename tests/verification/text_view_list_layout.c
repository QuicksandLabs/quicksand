#include "text_view_list_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);

int main(void) {
    size_t count = nondet_size_t(), index = nondet_size_t();
    __ESBMC_assume(count <= MAX_LENGTH);
    size_t bytes = view_list_payload(count);
    assert(bytes >= VIEW_LIST_PREFIX);
    assert(bytes - VIEW_LIST_PREFIX == count * VIEW_LIST_CELL);
    size_t borrowed = borrowed_view_list_payload(count);
    assert(borrowed == bytes - VIEW_LIST_PREFIX);
    if (index < count) {
        size_t offset = view_list_payload(index);
        assert(offset >= VIEW_LIST_PREFIX && offset < bytes);
        assert(offset + VIEW_LIST_CELL <= bytes);
        assert(borrowed_view_list_payload(index) + VIEW_LIST_CELL <= borrowed);
        assert(ALLOCATION_HEADER + borrowed_view_list_payload(index) + VIEW_LIST_CELL <= ALLOCATION_HEADER + borrowed);
        size_t address = view_list_address_offset(index);
        assert(address == view_list_address_offset(0) + (index << 4));
        assert(address + VIEW_LIST_CELL <= ALLOCATION_HEADER + bytes);
    }
    if (count < MAX_LENGTH) {
        size_t required = view_list_payload(count + 1);
        assert(required == bytes + VIEW_LIST_CELL);
        assert(borrowed_view_list_payload(count + 1) == borrowed + VIEW_LIST_CELL);
    }
    size_t start = nondet_size_t(), part = nondet_size_t(), width = nondet_size_t();
    __ESBMC_assume(start <= count && part <= count - start && (width == 1 || width == 2));
    size_t first = view_part_byte_offset(start, width);
    assert(first <= view_part_byte_offset(count, width));
    assert(first + part * width <= view_part_byte_offset(count, width));
    size_t prefix = nondet_size_t(), separator = nondet_size_t(), next = nondet_size_t();
    __ESBMC_assume(prefix <= MAX_LENGTH && next <= MAX_LENGTH && separator <= MAX_LENGTH);
    size_t joined = view_join_length(prefix, next, separator), checked = prefix;
    assert(joined >= prefix && joined >= next && joined >= separator);
    bool fits = checked_text_length(prefix, next, &checked) &&
                checked_text_length(checked, separator, &checked);
    assert(fits == (joined <= MAX_LENGTH));
    if (fits) assert(joined == checked);
    size_t available = nondet_size_t();
    __ESBMC_assume(available <= MAX_HEAP);
    if (heap_block_bytes(bytes) <= available) assert(bytes <= available);
    return 0;
}
