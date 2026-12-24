#ifndef QS_UNIT_PARSE_H
#define QS_UNIT_PARSE_H

#include <stdint.h>

static inline int64_t unit_prefix_length(const unsigned char *source, int64_t length,
                                          const unsigned char *suffix, int64_t units) {
    if (units < 0 || length <= units) return -1;
    int64_t prefix = length - units;
    for (int64_t i = 0; i < units; ++i)
        if (source[prefix + i] != suffix[i]) return -1;
    return prefix;
}

#endif
