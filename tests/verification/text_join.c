#include "heap_layout.h"
#include <assert.h>

#ifndef JOIN_PARTS
#define JOIN_PARTS 3
#endif

extern size_t nondet_size_t(void);

int main(void) {
    size_t start = nondet_size_t() & MAX_LENGTH, length = start;
    size_t parts[JOIN_PARTS], total = start;
    for (unsigned j = 0; j < JOIN_PARTS; ++j) {
        parts[j] = nondet_size_t() & UINT32_MAX;
        total += parts[j];
    }
    bool accepted = true;
    for (unsigned j = 0; j < JOIN_PARTS; ++j) {
        size_t previous = length;
        if (!checked_text_length(length, parts[j], &length)) {
            assert(length == previous);
            accepted = false;
            break;
        }
        assert(length == previous + parts[j] && length <= MAX_LENGTH);
    }
    assert(accepted == (total <= MAX_LENGTH));
    if (accepted) {
        assert(length == total);
        size_t cursor = start;
        for (unsigned j = 0; j < JOIN_PARTS; ++j) {
            assert(cursor + parts[j] <= length);
            cursor += parts[j];
        }
        assert(cursor == length);
    }
    return 0;
}
