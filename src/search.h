#ifndef QS_SEARCH_H
#define QS_SEARCH_H

#include "unicode.h"

typedef size_t (*FindByte)(const unsigned char *, size_t, unsigned char);

/* Language text spans are contiguous. Code-unit width is selected by
 * the typed operation, not carried in each span. */
typedef struct {
    const unsigned char *base;
    int64_t length;
} TextSpan;
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(TextSpan) == 16, "native text span is pointer and count");
#endif

typedef struct {
    TextSpan needle;
    FindByte find;
    int64_t cut, period, kept;
} Pattern;
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(Pattern) == 48, "pattern stores no encoding stride or width");
#endif

static inline unsigned span_unit(bool wide, TextSpan text, int64_t index) {
    const unsigned char *p = text.base + index * (wide ? 2 : 1);
    return wide ? read_unit16(p) : *p;
}

static inline int64_t split_point(TextSpan needle, bool reverse, int64_t *period, bool wide) {
    int64_t left = -1, right = 0, offset = 1, step = 1;
    while (right + offset < needle.length) {
        unsigned x = span_unit(wide, needle, right + offset), y = span_unit(wide, needle, left + offset);
        if (x == y) {
            if (offset == step) {
                right += step;
                offset = 1;
            } else ++offset;
        } else if ((x < y) != reverse) {
            right += offset;
            offset = 1;
            step = right - left;
        } else {
            left = right++;
            offset = step = 1;
        }
    }
    *period = step;
    return left + 1;
}

static inline Pattern prepare_pattern(TextSpan needle, FindByte find, bool wide) {
    Pattern pattern = {.needle = needle, .find = find};
    if (needle.length <= 16) return pattern;
    int64_t p, q;
    int64_t a = split_point(needle, false, &p, wide), b = split_point(needle, true, &q, wide);
    int64_t cut = a > b ? a : b;
    int64_t step = a > b ? p : q;
    pattern.cut = cut;
    bool repeated = cut + step <= needle.length;
    for (int64_t i = 0; repeated && i < cut; ++i)
        repeated = span_unit(wide, needle, i) == span_unit(wide, needle, i + step);
    if (repeated) {
        pattern.period = step;
        pattern.kept = needle.length - step;
    } else {
        int64_t right = needle.length - cut + 1;
        pattern.period = cut > right ? cut : right;
    }
    return pattern;
}

static inline int64_t find_span(const Pattern *pattern, TextSpan text, int64_t start, bool wide) {
    TextSpan needle = pattern->needle;
    if (!needle.length) return start <= text.length ? start : -1;
    int64_t cut = pattern->cut, end = text.length - needle.length, memory = 0;
    unsigned key = span_unit(wide, needle, cut);
    while (start <= end) {
        if (!wide && !memory && pattern->find) {
            start += (int64_t)pattern->find(text.base + start + cut, (size_t)(end - start + 1), key);
            if (start > end) break;
        }
        int64_t j = memory > cut ? memory : cut;
        while (j < needle.length && span_unit(wide, text, start + j) == span_unit(wide, needle, j)) ++j;
        if (j < needle.length) {
            start += pattern->period ? j - cut + 1 : 1;
            memory = 0;
            continue;
        }
        j = cut;
        while (j > memory && span_unit(wide, text, start + j - 1) == span_unit(wide, needle, j - 1)) --j;
        if (j <= memory) return start;
        start += pattern->period;
        memory = pattern->kept;
    }
    return -1;
}

static inline uint64_t count_unit16(const unsigned char *base, size_t length, uint16_t unit) {
    uint64_t count = 0;
    for (size_t j = 0; j < length; ++j)
        count += read_unit16(base + j * 2) == unit;
    return count;
}

static inline int64_t span_occurrences(TextSpan text, const Pattern *pattern, bool wide) {
    if (!pattern->needle.length) return text.length + 1;
    int64_t count = 0, start = 0;
    while ((start = find_span(pattern, text, start, wide)) >= 0) {
        ++count;
        start += pattern->needle.length;
    }
    return count;
}

#endif
