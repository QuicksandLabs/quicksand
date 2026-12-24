#ifndef QS_TEXT_SHORT_COPY_H
#define QS_TEXT_SHORT_COPY_H

#include <stdbool.h>
#include <stddef.h>

/* A join writes into a new allocation, disjoint from every source.
 * For short pieces load/store fixed-size head and tail words, both
 * within the requested span. Avoid the startup cost of a string move.
 * Larger inputs are left for the caller's contiguous copy routine. */
static inline __attribute__((always_inline)) bool copy_short_text(unsigned char *dst, const unsigned char *src, size_t n) {
    if (n > 16) return false;
    if (n >= 8) {
        __builtin_memcpy(dst, src, 8);
        __builtin_memcpy(dst + n - 8, src + n - 8, 8);
    } else if (n >= 4) {
        __builtin_memcpy(dst, src, 4);
        __builtin_memcpy(dst + n - 4, src + n - 4, 4);
    } else if (n >= 2) {
        __builtin_memcpy(dst, src, 2);
        __builtin_memcpy(dst + n - 2, src + n - 2, 2);
    } else if (n) *dst = *src;
    return true;
}

#endif
