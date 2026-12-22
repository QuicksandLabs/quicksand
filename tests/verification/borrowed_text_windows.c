#include "borrowed_layout.h"
#include <assert.h>

#ifndef TEXT_WINDOW_LIMIT
#define TEXT_WINDOW_LIMIT 8
#endif

extern uint32_t nondet_uint32_t(void);
extern unsigned nondet_unsigned(void);

int main(void) {
    unsigned char data[2 * TEXT_WINDOW_LIMIT];
    for (unsigned j = 0; j < TEXT_WINDOW_LIMIT; ++j) {
        data[2 * j] = (unsigned char)nondet_uint32_t();
        data[2 * j + 1] = (unsigned char)nondet_uint32_t();
    }
    uint32_t length = nondet_uint32_t() & (2 * TEXT_WINDOW_LIMIT - 1);
    if (length > TEXT_WINDOW_LIMIT) return 0;
    int64_t lo = (int8_t)nondet_uint32_t(), hi = (int8_t)nondet_uint32_t(), step = (int8_t)nondet_uint32_t();
    unsigned flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END | REL_STEP);
    bool utf8 = (nondet_unsigned() & 1) != 0;
    SliceWindow initial = {UINT32_MAX, UINT32_MAX}, actual = initial, expected = initial;
    Reason reason = contiguous_window(length, lo, hi, step, flags, &expected);
    if (reason == R_OK) {
        uint32_t end = flags & OMIT_END ? length : contiguous_bound(hi, length, flags & REL_END);
        assert(expected.first <= length && end <= length);
        bool first_ok = expected.first == 0 || expected.first == length || (data[expected.first] & 192) != 128;
        bool end_ok = end == 0 || end == length || (data[end] & 192) != 128;
        if (utf8 && (!first_ok || !end_ok)) reason = E_ENCODING;
    }
    assert(borrowed_text_window(data, length, lo, hi, step, flags, utf8, &actual) == reason);
    if (reason == R_OK) assert(actual.first == expected.first && actual.length == expected.length);
    else assert(actual.first == initial.first && actual.length == initial.length);
    actual = initial;
    expected = initial;
    reason = contiguous_window(length, lo, hi, step, flags, &expected);
    if (reason == R_OK) {
        uint32_t end = flags & OMIT_END ? length : contiguous_bound(hi, length, flags & REL_END);
        assert(expected.first <= length && end <= length);
        bool first_ok = expected.first == 0 || expected.first == length ||
                        (data[2 * expected.first + 1] & 0xfc) != 0xdc;
        bool end_ok = end == 0 || end == length || (data[2 * end + 1] & 0xfc) != 0xdc;
        if (!first_ok || !end_ok) reason = E_ENCODING;
    }
    assert(borrowed_wide_window(data, length, lo, hi, step, flags, &actual) == reason);
    if (reason == R_OK) {
        assert(actual.first == expected.first && actual.length == expected.length);
        assert(2 * actual.first <= 2 * length);
        assert(2 * actual.length <= 2 * (length - actual.first));
    } else assert(actual.first == initial.first && actual.length == initial.length);
    return 0;
}
