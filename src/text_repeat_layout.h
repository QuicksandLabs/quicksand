#ifndef QS_TEXT_REPEAT_LAYOUT_H
#define QS_TEXT_REPEAT_LAYOUT_H

#include "heap_layout.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { REPEAT_NONUNIT = 1u << 18 };

/*@ requires \valid(length);
    assigns *length;
    ensures \result <==> units <= MAX_LENGTH && (integer)units * times <= MAX_LENGTH;
    ensures \result ==> *length == (integer)units * times;
    ensures !\result ==> *length == \old(*length); */
static inline bool checked_repeated_length(size_t units, uint64_t times, size_t *length) {
    if (units > MAX_LENGTH) return false;
    if (!units) {
        *length = 0;
        return true;
    }
    if (times > MAX_LENGTH) return false;
    // Both factors fit 31 bits, so no variable division or overflowing
    // machine multiplication is needed to establish the length.
    uint64_t total = (uint64_t)units * times;
    if (total > MAX_LENGTH) return false;
    *length = (size_t)total;
    return true;
}

/*@ requires 0 < filled <= length;
    assigns \nothing;
    ensures \result <= filled && filled + \result <= length;
    ensures filled < length ==> \result > 0; */
static inline size_t repeat_copy_amount(size_t filled, size_t length) {
    size_t remaining = length - filled;
    return remaining < filled ? remaining : filled;
}

#endif
