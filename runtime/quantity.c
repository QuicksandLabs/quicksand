#include "runtime.h"
#include "unit_scale.h"

ScalarNumber rt_unit_parse(State *s, const Value *source, const Value *suffix, Type scalar) {
    if (source->length > suffix->length) {
        int64_t length = source->length - suffix->length;
        int64_t i = 0;
        for (; i < suffix->length; ++i)
            if (unit(*suffix, i) != unit(*source, length + i)) break;
        if (i == suffix->length) return rt_parse_int(s, data(*source), length, source->stride, scalar);
    }
    failure(s, E_INTEGER);
    return (ScalarNumber){.reason = E_INTEGER};
}

int rt_unit_scale(State *s, Value *dst, Value *source, Value *numerator, unsigned info, Value *denominator) {
    uint64_t bits;
    if (!unit_scale_bits(info & 255, source->bits, numerator->bits, denominator->bits, info >> 8, &bits))
        return failure(s, P_OVERFLOW);
    replace(dst, number(bits));
    return OK;
}
