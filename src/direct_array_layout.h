#ifndef QS_DIRECT_ARRAY_LAYOUT_H
#define QS_DIRECT_ARRAY_LAYOUT_H

#include "types.h"

/*@ requires \valid(bytes);
    assigns *bytes;
    ensures \result <==> count > 0 &&
      (width == 1 || width == 2 || width == 4 || width == 8) &&
      (integer)count * width <= MAX_STACK;
    ensures \result ==> (integer)count * width <= *bytes &&
      *bytes - (integer)count * width < 16 && *bytes % 16 == 0 && *bytes <= MAX_STACK;
    ensures !\result ==> *bytes == \old(*bytes);
*/
static inline bool direct_array_bytes(size_t count, size_t width, size_t *bytes) {
    if (!count || (width != 1 && width != 2 && width != 4 && width != 8) ||
        count > MAX_STACK / width) return false;
    *bytes = (count * width + 15) & ~(size_t)15;
    return true;
}
/* Native word-aligned stack frames may use the smaller eight-byte
 * rounding without reserving any array descriptor. */
static inline bool direct_array_words(size_t count, size_t width, size_t *words) {
    size_t bytes;
    if (!direct_array_bytes(count, width, &bytes)) return false;
    *words = (count * width + 7) / 8;
    return true;
}

/* Both native reverse emitters use this exact pair count and byte
 * endpoint. The prior frame check sets an upper bound on the payload. */
typedef struct { size_t pairs, last_offset; } DirectArrayReverse;

static inline bool direct_array_reverse(size_t count,size_t width,DirectArrayReverse *plan) {
    size_t bytes;
    if (!direct_array_bytes(count,width,&bytes)) return false;
    *plan=(DirectArrayReverse){count/2,(count-1)*width};
    return true;
}

/* Compile-time packing plan for a little-endian by-value argument word.
 * Only payload bytes are read, never the rounded stack padding. */
static inline unsigned direct_array_argument_bytes(size_t bytes, unsigned part) {
    if (bytes > 16 || part > 1 || bytes <= 8u * part) return 0;
    unsigned left = (unsigned)(bytes - 8u * part);
    return left > 8 ? 8 : left;
}

static inline unsigned direct_array_argument_piece(unsigned left) {
    return left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : left;
}

#endif
