#include "search.h"
#include <assert.h>

extern unsigned char nondet_uchar(void);
extern unsigned nondet_uint(void);
#ifndef SEARCH_BYTES
#define SEARCH_BYTES 4
#endif

static bool matches(const unsigned char *text, const unsigned char *needle, unsigned at, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (text[at + i] != needle[i]) return false;
    return true;
}

int main(void) {
    unsigned char text[SEARCH_BYTES], needle[SEARCH_BYTES];
    unsigned n = nondet_uint(), m = nondet_uint();
    if (n > SEARCH_BYTES || m > SEARCH_BYTES) return 0;
    for (unsigned i = 0; i < SEARCH_BYTES; ++i) {
        text[i] = nondet_uchar();
        needle[i] = nondet_uchar();
    }
    Pattern pattern = {.needle = {needle, m, 1}};
    TextSpan span = {text, n, 1};
    int64_t first = -1;
    unsigned count = 0;
    if (!m) {
        first = 0;
        count = n + 1;
    } else {
        for (unsigned at = 0; at + m <= n;) {
            if (matches(text, needle, at, m)) {
                if (first < 0) first = (int64_t)at;
                ++count;
                at += m;
            } else ++at;
        }
        assert(count * m <= n);
    }
    assert(find_span(&pattern, span, 0, false) == first);
    assert(span_occurrences(span, &pattern) == (int64_t)count);
    return 0;
}
