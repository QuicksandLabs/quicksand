#include "table_layout.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);

int main(void) {
    Type key = nondet_uint32_t(), value = nondet_uint32_t();
    uint32_t power = nondet_uint32_t(), pos = nondet_uint32_t();
    __ESBMC_assume(key >= BOOL && key <= F64 && (value == UNKNOWN || (value >= BOOL && value <= F64)));
    __ESBMC_assume(power >= 3 && power <= 29);
    uint32_t capacity = UINT32_C(1) << power;
    __ESBMC_assume(pos < capacity);
    bool flat = nondet_uint32_t() & 1;
    Type type = table_layout(key, value, flat);
    TableStorage layout = table_storage(type, capacity);
    size_t kw = element_bytes(key), vw = value ? element_bytes(value) : 0;
    assert(!layout.header);
    assert(kw <= 8 && vw <= 8);
    assert(layout.keys >= sizeof(Swiss) + (size_t)capacity + CTRL_BLOCK);
    assert(layout.keys % 8 == 0 && layout.values % 8 == 0);
    assert(layout.keys + ((size_t)pos + 1) * kw <= layout.values);
    assert(layout.values + ((size_t)pos + 1) * vw <= layout.bytes);
    assert(layout.values == layout.keys + (size_t)capacity * kw);
    assert(layout.bytes == layout.values + (size_t)capacity * vw);
    if (layout.bytes <= MAX_HEAP) {
        assert(layout.values <= UINT32_MAX);
        assert(capacity < UINT32_MAX / 2);
    }
    assert(table_limit(capacity) < capacity);
    Type text_type = table_layout((nondet_uint32_t() & 1) ? STR : UTF16, value, flat);
    TableStorage text = native_text_table_storage(text_type, capacity);
    assert(!text.header);
    assert(text.keys == layout.keys);
    assert(text.keys % 8 == 0 && text.values % 8 == 0);
    assert(text.keys + ((size_t)pos + 1) * sizeof(uint64_t) <= text.values);
    assert(text.values == text.keys + (size_t)capacity * sizeof(uint64_t));
    assert(text.values + ((size_t)pos + 1) * vw <= text.bytes);
    assert(text.bytes == text.values + (size_t)capacity * vw);
    if (text.bytes <= MAX_HEAP) assert(text.values <= UINT32_MAX);
    Type item_type = table_layout(key, (nondet_uint32_t() & 1) ? STR : UTF16, flat);
    TableStorage item = native_text_item_table_storage(item_type, capacity);
    assert(!item.header);
    assert(item.keys == layout.keys && item.values == layout.values);
    assert(item.keys % 8 == 0 && item.values % 8 == 0);
    assert(item.keys + ((size_t)pos + 1) * kw <= item.values);
    assert(item.values == item.keys + (size_t)capacity * kw);
    assert(item.values + ((size_t)pos + 1) * sizeof(uint64_t) <= item.bytes);
    assert(item.bytes == item.values + (size_t)capacity * sizeof(uint64_t));
    if (item.bytes <= MAX_HEAP) assert(item.values <= UINT32_MAX);
}
