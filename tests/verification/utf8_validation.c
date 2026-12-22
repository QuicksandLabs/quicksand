#include "unicode.h"
#include <assert.h>

extern unsigned nondet_uint(void);
extern unsigned char nondet_uchar(void);

/* Independently characterize canonical encodings by prefix bits, decoded
   scalar range, minimal encoding width and continuation bytes. */
static size_t canonical(const unsigned char *p, size_t n, uint32_t *scalar) {
    if (!n) return 0;
    unsigned lead = p[0];
    size_t width;
    uint32_t value, minimum;
    if (lead < 128) { *scalar = lead; return 1; }
    else if ((lead & 0xe0) == 0xc0) { width = 2; minimum = 0x80; value = lead & 31; }
    else if ((lead & 0xf0) == 0xe0) { width = 3; minimum = 0x800; value = lead & 15; }
    else if ((lead & 0xf8) == 0xf0) { width = 4; minimum = 0x10000; value = lead & 7; }
    else return 0;
    if (n < width) return 0;
    for (size_t j = 1; j < width; ++j) {
        if (p[j] < 128 || p[j] > 191) return 0;
        value = value * 64 + (p[j] - 128);
    }
    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return 0;
    *scalar = value;
    return width;
}

int main(void) {
    unsigned char bytes[4] = {nondet_uchar(), nondet_uchar(), nondet_uchar(), nondet_uchar()};
    size_t n = nondet_uint();
    __ESBMC_assume(n <= sizeof(bytes));
    uint32_t expected = 0, actual = 0;
    size_t width = canonical(bytes, n, &expected);
    assert(scalar_width(bytes, n) == width);
    assert(decode_utf8(bytes, n, &actual) == width);
    if (width) assert(actual == expected && width <= n);
    return 0;
}
