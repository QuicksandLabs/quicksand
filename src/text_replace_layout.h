#ifndef QS_TEXT_REPLACE_LAYOUT_H
#define QS_TEXT_REPLACE_LAYOUT_H

#include "heap_layout.h"

/* Every unit count is bounded by MAX_LENGTH. Products and the sum below
   therefore fit in uint64_t even when compiling on a narrower host. */
/*@ requires \valid(result);
    assigns *result;
    ensures \result <==>
      source <= MAX_LENGTH && 0 < needle <= MAX_LENGTH &&
      replacement <= MAX_LENGTH && matches <= MAX_LENGTH &&
      (integer)matches * needle <= source &&
      (integer)source - (integer)matches * needle + (integer)matches * replacement <= MAX_LENGTH;
    ensures \result ==> *result == (integer)source - (integer)matches * needle +
                                    (integer)matches * replacement;
    ensures !\result ==> *result == \old(*result);
*/
static inline bool checked_replaced_length(size_t source, size_t needle, size_t replacement,
                                           size_t matches, size_t *result) {
    if (source > MAX_LENGTH || !needle || needle > MAX_LENGTH || replacement > MAX_LENGTH ||
        matches > MAX_LENGTH) return false;
    uint64_t removed = (uint64_t)matches * needle;
    if (removed > source) return false;
    uint64_t length = source - removed + (uint64_t)matches * replacement;
    if (length > MAX_LENGTH) return false;
    *result = (size_t)length;
    return true;
}
#endif
