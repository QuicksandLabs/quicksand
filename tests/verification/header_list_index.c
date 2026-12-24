#include "../../runtime/runtime.h"
#include "scalar_cell.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern uint64_t nondet_uint64_t(void);

int main(void) {
    _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 3 * sizeof(uintptr_t)] = {0};
    unsigned char headers[3][16] = {{0}};
    Allocation *array = (Allocation *)(void *)storage;
    array->references = 37;
    for (unsigned j = 0; j < 3; ++j) {
        uintptr_t address = (uintptr_t)headers[j];
        __builtin_memcpy(array->data + j * sizeof(address), &address, sizeof(address));
    }
    uint32_t length = nondet_unsigned() % 4, checked = 0;
    uint64_t index = nondet_uint64_t();
    bool relative = nondet_unsigned() % 2;
    int64_t position = signed_bits(index);
    bool expected = position >= 0 && (uint64_t)position < length;
    if (relative) expected = position < 0 && position >= -(int64_t)length;
    bool valid = scalar_mutation_index(length, index, relative, false, &checked);
    assert(valid == expected);
    uint64_t machine = index;
    if (relative) {
        if (machine > UINT64_MAX - length) machine = machine - (UINT64_MAX - length) - 1;
        else machine += length;
    }
    assert(valid == (machine < length));
    if (valid) {
        assert(checked == machine);
        int64_t at = relative ? position + length : position;
        assert(checked == (uint32_t)at && checked < length);
        uintptr_t address;
        __builtin_memcpy(&address, array->data + (size_t)checked * sizeof(address), sizeof(address));
        assert(address == (uintptr_t)headers[checked]);
    }
    assert(array->references == 37);
    return 0;
}
