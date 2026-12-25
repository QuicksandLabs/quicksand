#include "direct_array_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);

#ifndef DIRECT_WIDTH
#define DIRECT_WIDTH 4
#endif

int main(void) {
    size_t count = nondet_size_t(), initial = nondet_size_t(), bytes = initial;
#if DIRECT_WIDTH == 1
    size_t payload_bytes = nondet_size_t();
    unsigned part = (unsigned)nondet_size_t();
    unsigned word = direct_array_argument_bytes(payload_bytes, part);
    assert((word != 0) == (part <= 1 && payload_bytes <= 16 &&
                          payload_bytes > 8u * part));
    if (word) {
        unsigned done = 0;
        assert(word <= 8 && 8u * part + word <= payload_bytes);
        for (unsigned j = 0; done < word && j < 3; ++j) {
            unsigned piece = direct_array_argument_piece(word - done);
            assert(piece == 1 || piece == 2 || piece == 4 || piece == 8);
            assert(piece <= word - done && 8 * done < 64);
            assert(8u * part + done + piece <= payload_bytes);
            done += piece;
        }
        assert(done == word);
    }
#endif
#if DIRECT_WIDTH
    const size_t width = DIRECT_WIDTH;
    size_t words = initial;
    bool accepted = direct_array_bytes(count, width, &bytes);
    assert(direct_array_words(count, width, &words) == accepted);
    DirectArrayReverse reverse={initial,initial};
    assert(direct_array_reverse(count,width,&reverse)==accepted);
    if (accepted) assert(reverse.pairs==count/2 && reverse.last_offset==(count-1)*width);
    else assert(reverse.pairs==initial && reverse.last_offset==initial);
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
        // The emitted in-place reverse advances one pointer and retreats
        // the other. With the known payload extent, each visited pair is
        // disjoint and contained, and the unsigned pointer comparison
        // continues exactly for the remaining pairs (odd or even).
        if (index < reverse.pairs) {
            size_t first=index*width, last=reverse.last_offset-first;
            assert(first+width<=last && last+width<=payload);
            assert(last>=width);
            assert((first+width<last-width)==(index+1<count/2));
        }
        /* Contiguous borrowed spans clip both endpoints to the
         * statically known owner extent. Empty spans preserve the base;
         * a nested span can only address bytes inside that payload. */
        size_t start = nondet_size_t(), stop = nondet_size_t();
        if (start > count) start = count;
        if (stop > count) stop = count;
        size_t length = stop > start ? stop - start : 0;
        size_t offset = length ? start * width : 0;
        assert(offset <= payload && length * width <= payload - offset);
        size_t child_start = nondet_size_t(), child_stop = nondet_size_t();
        if (child_start > length) child_start = length;
        if (child_stop > length) child_stop = length;
        size_t child_length = child_stop > child_start ? child_stop - child_start : 0;
        size_t child_offset = offset + (child_length ? child_start * width : 0);
        assert(child_offset <= payload && child_length * width <= payload - child_offset);
        if (index < child_length)
            assert(child_offset + index * width + width <= payload);
        // A relative negative index is represented as a machine word.
        // Valid distances map back into the payload; an excessive distance
        // remains a high unsigned value and fails the same bounds check.
        size_t distance = nondet_size_t();
        if (distance > 0 && distance <= SIZE_MAX / 2 + 1) {
            size_t effective = (size_t)(((__uint128_t)SIZE_MAX + 1 - distance + count) & SIZE_MAX);
            if (distance <= count) {
                assert(effective == count - distance);
                assert(effective < count);
                assert(effective * width + width <= payload);
            } else assert(effective >= count);
        }
    }
#else
    size_t width = nondet_size_t();
    if (width != 1 && width != 2 && width != 4 && width != 8) {
        assert(!direct_array_bytes(count, width, &bytes));
        assert(bytes == initial);
        size_t words = initial;
        assert(!direct_array_words(count, width, &words));
        assert(words == initial);
        DirectArrayReverse reverse={initial,initial};
        assert(!direct_array_reverse(count,width,&reverse));
        assert(reverse.pairs==initial && reverse.last_offset==initial);
    }
#endif
    return 0;
}
