#include "runtime.h"

int rt_project_address(State *s, Value *dst, Value *base, Value *index, unsigned flags) {
    int64_t pos = signed_bits(index->bits + (flags >> 31 ? (uint64_t)base->length : 0));
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    unsigned width = projected_width(flags);
    unsigned source = flags & 65535;
    *dst = number((uintptr_t)(dst + 1));
    if (!width) {
        dst[1] = (Value){.bits = (uintptr_t)base, .length = pos, .stride = source};
        return OK;
    }
    for (unsigned j = 0; j < width; ++j)
        dst[j + 1] = (Value){.bits = (uintptr_t)base, .length = pos, .stride = ROW_COLUMN + source + j};
    return OK;
}

static inline Value project(Value *address, unsigned offset) {
    return ((const Value *)(uintptr_t)address->bits)[offset];
}

int rt_project_get(State *s, Value *dst, Value *address, Value *ignored, unsigned offset) {
    (void)ignored;
    Value target = project(address, offset);
    Value *base = (Value *)(uintptr_t)target.bits;
    if ((uint64_t)target.length >= (uint64_t)base->length) return failure(s, P_INDEX);
    if (target.stride >= ROW_COLUMN)
        return row_projection(s, base, dst, target.length, (unsigned)target.stride - ROW_COLUMN, false);
    *dst = list_value(*base, target.length, element((Type)target.stride));
    return OK;
}

int rt_project_set(State *s, Value *address, Value *src, Value *ignored, unsigned offset) {
    (void)ignored;
    Value target = project(address, offset);
    Value *base = (Value *)(uintptr_t)target.bits;
    if ((uint64_t)target.length >= (uint64_t)base->length) return failure(s, P_INDEX);
    if (target.stride >= ROW_COLUMN)
        return row_projection(s, base, src, target.length, (unsigned)target.stride - ROW_COLUMN, true);
    Type type = (Type)target.stride;
    if (unique(s, base, 0, type)) return ERROR;
    store_element(base, target.length, *src, element(type));
    return OK;
}

void rt_project_equal(State *s, Value *dst, Value *a, Value *b, unsigned invert) {
    (void)s;
    if (invert >> 31) {
        unsigned left = (invert >> 15) & 32767, right = invert & 32767;
        bool disjoint;
        if (invert & (1u << 30)) {
            Value x = project(a, 0), y = project(b, 0);
            disjoint = x.bits != y.bits || x.length != y.length ||
                       x.stride + left <= y.stride || y.stride + right <= x.stride;
        } else {
            disjoint = a->bits < b->bits ? b->bits - a->bits >= left * SLOT_SIZE :
                                           a->bits - b->bits >= right * SLOT_SIZE;
        }
        *dst = number(disjoint);
        return;
    }
    Value x = project(a, 0), y = project(b, 0);
    bool same = x.bits == y.bits && x.length == y.length && x.stride == y.stride;
    *dst = number(same != (invert != 0));
}
