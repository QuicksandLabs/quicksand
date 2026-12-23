#include "direct_array_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);

#ifndef DIRECT_WIDTH
#define DIRECT_WIDTH 4
#endif

int main(void) {
    size_t count = nondet_size_t(), initial = nondet_size_t(), bytes = initial;
#if DIRECT_WIDTH
    const size_t width = DIRECT_WIDTH;
    size_t words = initial;
    bool accepted = direct_array_bytes(count, width, &bytes);
    assert(direct_array_words(count, width, &words) == accepted);
    assert(accepted == (count > 0 && count <= MAX_STACK / width));
    if (!accepted) assert(words == initial);
    else {
        assert(count * width <= words * 8 && words * 8 - count * width < 8);
        assert(words * 8 <= bytes);
    }
    if (!accepted) assert(bytes == initial);
    else {
        size_t payload = count * width, index = nondet_size_t();
        assert(payload <= bytes && bytes - payload < 16 && bytes % 16 == 0 && bytes <= MAX_STACK);
        assert((payload + 7) / 8 * 8 <= bytes);
        if (index < count) assert(index * width + width <= payload);
    }
#else
    size_t width = nondet_size_t();
    if (width != 1 && width != 2 && width != 4 && width != 8) {
        assert(!direct_array_bytes(count, width, &bytes));
        assert(bytes == initial);
        size_t words = initial;
        assert(!direct_array_words(count, width, &words));
        assert(words == initial);
    }
#endif
    return 0;
}
