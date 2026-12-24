#include "text_edit.h"
#include <assert.h>

extern uint32_t nondet_uint(void);

static bool valid_scalar(uint32_t c) {
    return c <= 0x10ffff && (c < 0xd800 || c > 0xdfff);
}

int main(void) {
    uint32_t first = nondet_uint(), second = nondet_uint(), decoded_first = 0, decoded_second = 0;
    __ESBMC_assume(valid_scalar(first) && valid_scalar(second));
    unsigned char input[8] = {0};
    uint32_t position = nondet_uint(), replacement = nondet_uint();
#if EDIT_ENCODING == 16
    size_t a = encode_utf16(input, first), b = encode_utf16(input + 2 * a, second);
    __ESBMC_assume(position < a + b && replacement <= UINT16_MAX);
    uint16_t original = read_unit16(input + 2 * position);
    bool accepted = utf16_edit_unit(original, (uint16_t)replacement);
    store_unit16(input + 2 * position, (uint16_t)replacement);
    size_t new_a = decode_utf16(input, a + b, &decoded_first);
    size_t new_b = decode_utf16(input + 2 * a, b, &decoded_second);
#else
    size_t a = encode_utf8(input, first), b = encode_utf8(input + a, second);
    __ESBMC_assume(position < a + b && replacement <= UINT8_MAX);
    bool accepted = utf8_edit_span(input, (int64_t)(a + b), 1, position, (unsigned char)replacement);
    input[position] = (unsigned char)replacement;
    size_t new_a = decode_utf8(input, a + b, &decoded_first);
    size_t new_b = decode_utf8(input + a, b, &decoded_second);
#endif
    assert(accepted == (new_a == a && new_b == b));
    if (accepted) {
        assert(valid_scalar(decoded_first) && valid_scalar(decoded_second));
        if (position < a) assert(decoded_second == second);
        else assert(decoded_first == first);
    }
    return 0;
}
