#include "text_trim.h"
#include <assert.h>

extern uint32_t nondet_uint(void);

#ifndef TRIM_ENCODING
#define TRIM_ENCODING 8
#endif

static bool space_reference(uint32_t c) {
    return (c >= 9 && c <= 13) || (c >= 28 && c <= 32) || c == 0x85 || c == 0xa0 ||
           c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
           c == 0x202f || c == 0x205f || c == 0x3000;
}

static bool valid_scalar(uint32_t c) {
    return c <= 0x10ffff && (c < 0xd800 || c > 0xdfff);
}

static TrimWindow expected(size_t a, size_t b, bool left, bool right, unsigned mode) {
    size_t start = 0, end = a + b;
    if (mode != RSTRIP && left) {
        start = a;
        if (right) start = end;
    }
    if (mode != LSTRIP && start < end && right) {
        end = a;
        if (start < end && left) end = 0;
    }
    return (TrimWindow){(int64_t)start, (int64_t)end};
}

int main(void) {
    uint32_t first = nondet_uint(), second = nondet_uint(), member = nondet_uint();
    __ESBMC_assume(valid_scalar(first) && valid_scalar(second) && valid_scalar(member));
    unsigned mode = nondet_uint();
    __ESBMC_assume(mode >= STRIP && mode <= RSTRIP);
    unsigned char text[8] = {0}, set[4] = {0};
#if TRIM_ENCODING == 8
    size_t a = encode_utf8(text, first), b = encode_utf8(text + a, second);
    size_t n = encode_utf8(set, member);
    TextSpan subject = {text, (int64_t)(a+b), 1}, chars = {set, (int64_t)n, 1};
    TrimWindow implicit = trim_default8(subject, mode);
    TrimWindow explicit = trim_set(subject, chars, UTF8, mode);
#else
    size_t a = encode_utf16(text, first), b = encode_utf16(text + a * 2, second);
    size_t n = encode_utf16(set, member);
    TextSpan subject = {text, (int64_t)(a+b), 2}, chars = {set, (int64_t)n, 2};
    TrimWindow implicit = trim_default16(subject, mode);
    TrimWindow explicit = trim_set(subject, chars, UTF16, mode);
#endif
    TrimWindow default_expected = expected(a, b, space_reference(first), space_reference(second), mode);
    TrimWindow set_expected = expected(a, b, first == member, second == member, mode);
    assert(implicit.start == default_expected.start && implicit.end == default_expected.end);
    assert(explicit.start == set_expected.start && explicit.end == set_expected.end);
    assert(implicit.start >= 0 && implicit.start <= implicit.end && implicit.end <= subject.length);
    assert(explicit.start >= 0 && explicit.start <= explicit.end && explicit.end <= subject.length);
    return 0;
}
