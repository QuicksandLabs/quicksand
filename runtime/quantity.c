#include "runtime.h"
#include "unit_scale.h"

int rt_parse_int(State *s, Value *dst, Value *text, Value *unused, unsigned type);

int rt_unit_parse(State *s, Value *dst, Value *source, Value *suffix, unsigned scalar) {
    if (source->length <= suffix->length) return failure(s, E_INTEGER);
    Value text = *source;
    text.length -= suffix->length;
    for (int64_t i = 0; i < suffix->length; ++i) {
        if (unit(*suffix, i) != unit(*source, text.length + i)) return failure(s, E_INTEGER);
    }
    return rt_parse_int(s, dst, &text, NULL, scalar);
}

int rt_unit_scale(State *s, Value *dst, Value *source, Value *numerator, unsigned info, Value *denominator) {
    uint64_t bits;
    if (!unit_scale_bits(info & 255, source->bits, numerator->bits, denominator->bits, info >> 8, &bits))
        return failure(s, P_OVERFLOW);
    replace(dst, number(bits));
    return OK;
}
