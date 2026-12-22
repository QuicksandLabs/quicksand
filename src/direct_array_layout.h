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
#endif
