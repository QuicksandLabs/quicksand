#ifndef QS_RELOCATION_H
#define QS_RELOCATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*@
    requires \valid(data + (0 .. 3));
    requires -2147483648 <= delta <= 2147483647;
    assigns data[0 .. 3];
    ensures data[0] + 256 * data[1] + 65536 * data[2] + 16777216 * data[3]
        == (delta < 0 ? delta + 4294967296 : delta);
*/
static inline void write_encoded32(uint8_t *data, int64_t delta) {
    uint32_t bits = (uint32_t)(delta < 0 ? delta + INT64_C(4294967296) : delta);
    data[0] = (uint8_t)(bits % 256);
    data[1] = (uint8_t)(bits / 256 % 256);
    data[2] = (uint8_t)(bits / 65536 % 256);
    data[3] = (uint8_t)(bits / 16777216);
}

/*@
    requires size == 0 || \valid(data + (0 .. size - 1));
    assigns data[0 .. size - 1];
    behavior rejected:
        assumes at + 4 > size || delta < -2147483648 || delta > 2147483647;
        assigns \nothing;
        ensures \result == 0;
    behavior accepted:
        assumes at + 4 <= size && -2147483648 <= delta <= 2147483647;
        assigns data[at .. at + 3];
        ensures \result == 1;
        ensures data[at] + 256 * data[at + 1] + 65536 * data[at + 2] + 16777216 * data[at + 3]
            == (delta < 0 ? delta + 4294967296 : delta);
    complete behaviors;
    disjoint behaviors;
*/
static inline bool put_displacement32(uint8_t *data, size_t size, size_t at, int64_t delta) {
    if (size < 4 || at > size - 4 || delta < INT32_MIN || delta > INT32_MAX) return false;
    write_encoded32(data + at, delta);
    return true;
}

/*@
    requires size == 0 || \valid(data + (0 .. size - 1));
    assigns data[0 .. size - 1];
    behavior rejected:
        assumes at + 4 > size || target - origin < -2147483648 || target - origin > 2147483647;
        assigns \nothing;
        ensures \result == 0;
    behavior accepted:
        assumes at + 4 <= size && -2147483648 <= target - origin <= 2147483647;
        assigns data[at .. at + 3];
        ensures \result == 1;
        ensures data[at] + 256 * data[at + 1] + 65536 * data[at + 2] + 16777216 * data[at + 3]
            == (target < origin ? target - origin + 4294967296 : target - origin);
    complete behaviors;
    disjoint behaviors;
*/
static inline bool put_relative32(uint8_t *data, size_t size, size_t at, uint64_t origin, uint64_t target) {
    if (size < 4 || at > size - 4) return false;
    int64_t delta;
    if (target >= origin) {
        if (target - origin > INT32_MAX) return false;
        delta = (int64_t)(target - origin);
    } else {
        if (origin - target > UINT64_C(2147483648)) return false;
        delta = -(int64_t)(origin - target);
    }
    write_encoded32(data + at, delta);
    return true;
}

#endif
