#ifndef QS_RISC_RELOCATION_H
#define QS_RISC_RELOCATION_H

#include <stdbool.h>
#include <stdint.h>

static inline bool arm_branch_offset(uint32_t *word, int64_t delta, bool conditional) {
    int64_t limit = conditional ? 1048576 : 134217728;
    if (delta < -limit || delta >= limit || delta % 4) return false;
    uint32_t bits = (uint32_t)delta;
    *word |= conditional ? (bits & 0x1ffffc) << 3 : (bits >> 2) & 0x03ffffff;
    return true;
}

static inline bool arm_page_offset(uint32_t words[2], uint64_t origin, uint64_t target) {
    int64_t pages = (int64_t)(target >> 12) - (int64_t)(origin >> 12);
    if (pages < -1048576 || pages >= 1048576) return false;
    uint32_t bits = (uint32_t)pages;
    words[0] |= ((bits & 3) << 29) | ((bits & 0x1ffffc) << 3);
    words[1] |= ((uint32_t)target & 4095) << 10;
    return true;
}

static inline bool rv_branch_offset(uint32_t *word, int64_t delta) {
    if (delta < -4096 || delta >= 4096 || delta % 4) return false;
    uint32_t bits = (uint32_t)delta;
    *word |= ((bits & 4096) << 19) | ((bits & 2048) >> 4) | ((bits & 2016) << 20) | ((bits & 30) << 7);
    return true;
}

static inline bool rv_jump_offset(uint32_t *word, int64_t delta) {
    if (delta < -1048576 || delta >= 1048576 || delta % 4) return false;
    uint32_t bits = (uint32_t)delta;
    *word |= ((bits & 0x100000) << 11) | (bits & 0xff000) | ((bits & 0x800) << 9) | ((bits & 0x7fe) << 20);
    return true;
}

static inline bool rv_paired_offset(uint32_t words[2], int64_t delta) {
    if (delta < (int64_t)INT32_MIN - 2048 || delta > (int64_t)INT32_MAX - 2048) return false;
    words[0] |= (uint32_t)(delta + 2048) & ~4095u;
    words[1] |= ((uint32_t)delta & 4095) << 20;
    return true;
}

#endif
