#include "runtime.h"

int rt_stack_args(State *s, Value *dst, Value *inputs, unsigned char *data, uint64_t info, uint64_t spreads) {
    Type item_type = element(instruction_type(info));
    size_t width = element_bytes(item_type);
    size_t capacity = info >> 32, count = stack_count(info);
    if (!count || count > 64 || capacity > MAX_STACK / width) return failure(s, P_STACK);
    size_t length = 0;
    for (size_t j = 0; j < count; ++j) {
        unsigned char *out = data + length * width;
        if (spreads & (UINT64_C(1) << j)) {
            Value list = inputs[j];
            if ((size_t)list.length > capacity - length) return failure(s, P_STACK);
            copy_elements(out, list, width);
            length += (size_t)list.length;
        } else {
            if (length == capacity) return failure(s, P_STACK);
            if (width == sizeof(Value)) __builtin_memcpy(out, inputs + j, sizeof(Value));
            else store_cell(out, number(inputs[j].bits), item_type);
            ++length;
        }
    }
    replace(dst, (Value){.bits = (uintptr_t)data, .length = (int64_t)length, .stride = (int64_t)width});
    return OK;
}
