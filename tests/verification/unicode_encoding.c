#include "unicode.h"
#include <assert.h>

extern uint32_t nondet_uint(void);

int main(void) {
    uint32_t value = nondet_uint();
    __ESBMC_assume(value <= 0x10ffffu);
    __ESBMC_assume(value < 0xd800u || value > 0xdfffu);
    unsigned char narrow[5] = {0, 0, 0, 0, 0xa5};
    unsigned char wide[6] = {0, 0, 0, 0, 0xa5, 0x5a};
    uint32_t decoded = 0;
    size_t bytes = encode_utf8(narrow, value);
    assert(bytes >= 1 && bytes <= 4);
    assert(encode_utf8(NULL, value) == bytes);
    assert(decode_utf8(narrow, bytes, &decoded) == bytes && decoded == value);
    assert(narrow[4] == 0xa5);
    size_t units = encode_utf16(wide, value);
    assert(units >= 1 && units <= 2);
    assert(encode_utf16(NULL, value) == units);
    assert(decode_utf16(wide, units, &decoded) == units && decoded == value);
    assert(wide[4] == 0xa5 && wide[5] == 0x5a);
    return 0;
}
