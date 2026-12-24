#ifndef QS_TEXT_JOIN_COPY_H
#define QS_TEXT_JOIN_COPY_H

#include "text_short_copy.h"

static __attribute__((noinline)) void copy_join_piece(unsigned char *dst, const unsigned char *src, size_t n) {
    if (!copy_short_text(dst, src, n)) move_bytes(dst, src, n);
}

#endif
