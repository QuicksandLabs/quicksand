#include "search.h"
#include <assert.h>

extern unsigned char nondet_uchar(void);
extern unsigned nondet_uint(void);
#ifndef SEARCH_BYTES
#define SEARCH_BYTES 4
#endif
#ifndef SEARCH_WIDTH
#define SEARCH_WIDTH 1
#endif

static bool matches(const unsigned char *text, const unsigned char *needle, unsigned at, unsigned n, unsigned width) {
    for (unsigned i = 0; i < n; ++i)
        for (unsigned byte = 0; byte < width; ++byte)
            if (text[(at + i) * width + byte] != needle[i * width + byte]) return false;
    return true;
}

int main(void) {
    unsigned char text[SEARCH_BYTES * SEARCH_WIDTH], needle[SEARCH_BYTES * SEARCH_WIDTH];
    unsigned n = nondet_uint(), m = nondet_uint();
    bool wide = SEARCH_WIDTH == 2;
    unsigned width = SEARCH_WIDTH;
    if (n > SEARCH_BYTES || m > SEARCH_BYTES) return 0;
    for (unsigned i = 0; i < SEARCH_BYTES; ++i) {
        for (unsigned byte = 0; byte < SEARCH_WIDTH; ++byte) {
            text[i * SEARCH_WIDTH + byte] = nondet_uchar();
            needle[i * SEARCH_WIDTH + byte] = nondet_uchar();
        }
    }
    /* For these short needles prepare_pattern returns this exact shape. */
    Pattern pattern = {.needle = {needle, m, width}, .wide = wide};
    TextSpan span = {text, n, width};
    int64_t first = -1;
    unsigned count = 0;
    if (!m) {
        first = 0;
        count = n + 1;
    } else {
        for (unsigned at = 0; at + m <= n;) {
            if (matches(text, needle, at, m, width)) {
                if (first < 0) first = (int64_t)at;
                ++count;
                at += m;
            } else ++at;
        }
        assert(count * m <= n);
    }
    assert(find_span(&pattern, span, 0, wide) == first);
    assert(span_occurrences(span, &pattern) == (int64_t)count);
    if (wide && m == 1)
        assert(count_unit16(text, n, read_unit16(needle)) == count);
    return 0;
}
