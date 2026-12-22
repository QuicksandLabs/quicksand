#include "types.h"
#include "heap_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);

static void text_bound(void) {
    size_t first = nondet_size_t(), second = nondet_size_t();
    size_t initial = nondet_size_t(), length = initial;
    bool accepted = checked_text_length(first, second, &length);
    bool fits = first <= MAX_LENGTH && second <= MAX_LENGTH - first;
    assert(accepted == fits);
    if (accepted) {
        assert(length == first + second);
        assert(length <= MAX_LENGTH);
        assert(TEXT_PREFIX + length + 1 > length);
        assert(first <= length && second <= length);
    } else assert(length == initial);
}

int main(void) {
    size_t generic = nondet_size_t(), owned = nondet_size_t(), static_text = nondet_size_t();
    size_t limit = MAX_STACK / SLOT_SIZE;
    if (generic <= limit && owned <= limit - generic && static_text <= limit - generic - owned) {
        size_t first_owner = whole_slot_offset(generic, 0);
        size_t first_static = whole_slot_offset(generic, owned);
        size_t end = whole_slot_offset(generic, owned + static_text);
        assert(first_owner == generic * SLOT_SIZE);
        assert(first_owner <= first_static && first_static <= end && end <= MAX_STACK);
        assert(end % WHOLE_SLOT_SIZE == 0);
        assert(frame_zero_words(generic, owned + static_text) * sizeof(uint64_t) == end);
        size_t i = nondet_size_t(), j = nondet_size_t();
        if (i < owned && j < static_text) {
            size_t left = whole_slot_offset(generic, i);
            size_t right = whole_slot_offset(generic, owned + j);
            assert(left >= first_owner && left + WHOLE_SLOT_SIZE <= first_static);
            assert(right >= first_static && right + WHOLE_SLOT_SIZE <= end);
            assert(left + WHOLE_SLOT_SIZE <= right);
        }
        if (i < generic && j < owned + static_text)
            assert(i * SLOT_SIZE + SLOT_SIZE <= whole_slot_offset(generic, j));
        if (i < j && j < owned + static_text)
            assert(whole_slot_offset(generic, i) + WHOLE_SLOT_SIZE <= whole_slot_offset(generic, j));
        if (!generic) assert(first_owner == 0);
    }
    text_bound();
    return 0;
}
