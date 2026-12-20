#include "runtime.h"

#if !__STDC_HOSTED__
void *memset(void *dst, int byte, size_t length) {
    void *out = dst;
    __asm__ volatile("rep stosb" : "+D"(out), "+c"(length) : "a"(byte) : "memory");
    return dst;
}

void *memcpy(void *restrict dst, const void *restrict src, size_t length) {
    move_bytes(dst, src, length);
    return dst;
}

void *memmove(void *dst, const void *src, size_t length) {
    if ((uintptr_t)dst <= (uintptr_t)src) {
        move_bytes(dst, src, length);
        return dst;
    }
    unsigned char *out = dst;
    const unsigned char *in = src;
    while (length >= 16) {
        unsigned char chunk[16];
        length -= 16;
        __builtin_memcpy(chunk, in + length, sizeof(chunk));
        __builtin_memcpy(out + length, chunk, sizeof(chunk));
    }
    while (length) {
        --length;
        out[length] = in[length];
    }
    return dst;
}
#endif
