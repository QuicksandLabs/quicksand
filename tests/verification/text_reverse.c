#include "text_reverse.h"
#include <assert.h>

extern uint32_t nondet_uint(void);

static bool valid_scalar(uint32_t c) {
    return c <= 0x10ffff && (c < 0xd800 || c > 0xdfff);
}

int main(void) {
    uint32_t first = nondet_uint(), second = nondet_uint();
    __ESBMC_assume(valid_scalar(first) && valid_scalar(second));
    unsigned char input[8] = {0}, out[8] = {0}, expected[8] = {0}, twice[8] = {0};
#if REVERSE_ENCODING == 16
    size_t a = encode_utf16(input, first), b = encode_utf16(input + a * 2, second);
    size_t c = encode_utf16(expected, second), d = encode_utf16(expected + c * 2, first);
    reverse_text16(out, input, a + b);
    reverse_text16(twice, out, a + b);
    assert(a + b == c + d);
    for (size_t i = 0; i < (a + b) * 2; ++i) {
        assert(out[i] == expected[i]);
        assert(twice[i] == input[i]);
    }
#else
    size_t a = encode_utf8(input, first), b = encode_utf8(input + a, second);
    size_t c = encode_utf8(expected, second), d = encode_utf8(expected + c, first);
    reverse_text8(out, input, a + b);
    reverse_text8(twice, out, a + b);
    assert(a + b == c + d);
    for (size_t i = 0; i < a + b; ++i) {
        assert(out[i] == expected[i]);
        assert(twice[i] == input[i]);
    }
#endif
    return 0;
}
