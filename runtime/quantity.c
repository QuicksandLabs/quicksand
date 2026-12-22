#include "runtime.h"
#include "unit_scale.h"
#include "unit_parse.h"

ScalarNumber rt_unit_parse_source(State *s, const unsigned char *source, int64_t length, int64_t stride,
                                   const Value *suffix, Type scalar) {
    int64_t prefix = unit_prefix_length(source, length, stride, data(*suffix), suffix->length, suffix->stride);
    if (prefix >= 0) return rt_parse_int(s, source, prefix, stride, scalar);
    failure(s, E_INTEGER);
    return (ScalarNumber){.reason = E_INTEGER};
}

ScalarNumber rt_unit_parse(State *s, const Value *source, const Value *suffix, Type scalar) {
    return rt_unit_parse_source(s, data(*source), source->length, source->stride, suffix, scalar);
}

int rt_unit_scale(State *s, Value *dst, Value *source, Value *numerator, unsigned info, Value *denominator) {
    uint64_t bits;
    if (!unit_scale_bits(info & 255, source->bits, numerator->bits, denominator->bits, info >> 8, &bits))
        return failure(s, P_OVERFLOW);
    replace(dst, number(bits));
    return OK;
}
