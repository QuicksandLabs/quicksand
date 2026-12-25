#include "format_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern size_t nondet_size_t(void);

#ifndef FORMAT_PART_LIMIT
#define FORMAT_PART_LIMIT 8
#endif

int main(void) {
    unsigned words = 0;
    for (unsigned j = 0; j < FORMAT_PART_LIMIT; ++j) {
        Type type = nondet_unsigned() & 255;
        unsigned width = format_part_words(type);
        if (!width) return 0;
        assert(width == 1 || width == 2);
        assert((width == 2) == (byte_string(type) || format_scalar_list(type)));
        words += width;
        assert(words <= 2 * (j + 1));
    }
    size_t used = nondet_size_t(), limit = nondet_size_t(), bytes = nondet_size_t();
    size_t next = SIZE_MAX;
    bool fits = used <= limit && bytes <= limit - used;
    assert(format_length_step(used, limit, bytes, &next) == fits);
    if (fits) assert(next == used + bytes && next <= limit);
    else assert(next == SIZE_MAX);
    unsigned blocks = nondet_unsigned();
    next = SIZE_MAX;
    bool valid = blocks && blocks <= MAX_STACK / 16;
    assert(format_fixed_capacity(blocks, &next) == valid);
    if (valid) assert(next + TEXT_PREFIX + 1 == (size_t)blocks * 16 && next <= MAX_STACK);
    else assert(next == SIZE_MAX);
    return 0;
}
