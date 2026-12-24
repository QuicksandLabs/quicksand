#include "runtime.h"
#include "unit_parse.h"
#include "unit_scale.h"

ScalarNumber rt_unit_parse_spans(State *s, const unsigned char *source, int64_t length,
                                 const unsigned char *suffix, int64_t suffix_length, Type scalar) {
    int64_t prefix = unit_prefix_length(source, length, suffix, suffix_length);
    if (prefix >= 0) return rt_parse_int(s, source, prefix, scalar);
    failure(s, E_INTEGER);
    return (ScalarNumber){.reason = E_INTEGER};
}

ScalarNumber rt_unit_parse_native(State *s, const unsigned char *source, int64_t length,
                                   unsigned char *suffix, Type scalar) {
    return rt_unit_parse_spans(s, source, length, whole_text_chars(suffix),
                               (int64_t)whole_text_length(suffix), scalar);
}

ScalarNumber rt_unit_parse_whole(State *s, unsigned char *source, unsigned char *suffix, Type scalar) {
    return rt_unit_parse_native(s, whole_text_chars(source), (int64_t)whole_text_length(source), suffix, scalar);
}

ScalarNumber rt_unit_scale_integer(State *s, uint64_t bits, uint64_t numerator, uint64_t denominator, unsigned info) {
    ScalarNumber result = {0};
    if (!unit_scale_integer_bits(info & 255, bits, numerator, denominator, info >> 8, &result.bits)) {
        result.reason = P_OVERFLOW;
        failure(s, result.reason);
    }
    return result;
}

ScalarNumber rt_unit_scale_real(State *s, uint64_t bits, uint64_t numerator, uint64_t denominator, unsigned info) {
    (void)s;
    ScalarNumber result = {0};
    unit_scale_real_bits(info & 255, bits, numerator, denominator, info >> 8, &result.bits);
    return result;
}
