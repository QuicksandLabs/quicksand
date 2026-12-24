#ifndef QS_TABLE_SEED_H
#define QS_TABLE_SEED_H

#include "runtime.h"

static int next_seed(State *s, uint64_t *seed) {
    if (!s->hash_source) {
        uint64_t source;
        unsigned char *p = (unsigned char *)&source;
        size_t left = sizeof(source);
        while (left) {
            long n = linux_call(318, (long)(uintptr_t)p, (long)left, 0, 0, 0, 0);
            if (n == -4) continue;
            if (n <= 0) return failure(s, E_RANDOM);
            p += n;
            left -= (size_t)n;
        }
        s->hash_source = source;
    }
    uint64_t x = (s->hash_source += UINT64_C(0x9e3779b97f4a7c15));
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    *seed = x ^ (x >> 31);
    return OK;
}

#endif
