#include "types.h"
#include "heap_layout.h"
#include "scalar_abi.h"
#include <assert.h>

extern size_t nondet_size_t(void);
extern uint64_t nondet_uint64_t(void);

static void affix_bound(void) {
    size_t length = nondet_size_t(), count = nondet_size_t(), initial = nondet_size_t(), at = initial;
    bool starts = nondet_size_t() != 0;
    bool accepted = checked_affix_offset(length, count, starts, &at);
    assert(accepted == (count <= length));
    if (accepted) {
        assert(at + count <= length);
        if (starts) assert(at == 0);
        else assert(at + count == length);
        size_t i = nondet_size_t();
        if (i < count) assert(at + i < length);
    } else assert(at == initial);
}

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

static void packed_bound(void) {
    size_t generic = nondet_size_t(), whole = nondet_size_t(), packed = nondet_size_t();
    size_t limit = MAX_STACK / SLOT_SIZE;
    if (generic <= limit && whole <= limit - generic && packed <= limit - generic - whole) {
        size_t first = packed_slot_offset(generic, whole, 0);
        size_t end = packed_slot_offset(generic, whole, packed);
        assert(first == whole_slot_offset(generic, whole));
        assert(end == first + 16 * packed && end <= MAX_STACK);
        assert(frame_zero_words(generic, whole + 2 * packed) * sizeof(uint64_t) == end);
        size_t i = nondet_size_t(), j = nondet_size_t();
        if (i < packed) {
            size_t slot = packed_slot_offset(generic, whole, i);
            assert(slot >= first && slot + 16 <= end);
            assert(slot % sizeof(uint64_t) == 0);
            if (i < j && j < packed) assert(slot + 16 <= packed_slot_offset(generic, whole, j));
        }
    }
}

static void dynamic_slice_bound(void) {
    size_t g = nondet_size_t(), w = nondet_size_t(), p = nondet_size_t(), d = nondet_size_t();
    size_t limit = MAX_STACK / SLOT_SIZE;
    if (g <= limit && w <= limit - g && p <= limit - g - w && d <= limit - g - w - p) {
        size_t first = dynamic_slice_slot_offset(g, w, p, 0);
        size_t end = dynamic_slice_slot_offset(g, w, p, d);
        assert(first == packed_slot_offset(g, w, p));
        assert(end == first + 24 * d && end <= MAX_STACK);
        assert(frame_zero_words(g, w + 2 * p + 3 * d) * sizeof(uint64_t) == end);
        size_t i = nondet_size_t(), j = nondet_size_t();
        if (i < d) {
            size_t at = dynamic_slice_slot_offset(g, w, p, i);
            assert(at >= first && at + 24 <= end && at % 8 == 0);
            if (i < j && j < d) assert(at + 24 <= dynamic_slice_slot_offset(g, w, p, j));
        }
    }
}

static void scalar_argument_layout(void) {
    size_t gp = nondet_size_t(), fp = nondet_size_t(), stack = nondet_size_t();
    if (gp <= SYSV_GPRS && fp <= SYSV_SSE && stack <= 62) {
        ScalarCallLayout layout = {(unsigned)gp, (unsigned)fp, (unsigned)stack};
        bool real = nondet_size_t() != 0;
        unsigned place = scalar_arg_place(&layout, real);
        if (real && fp < SYSV_SSE) {
            assert(place == ARG_SSE + fp && layout.fp == fp + 1);
            assert(layout.gp == gp && layout.stack == stack);
        } else if (!real && gp < SYSV_GPRS) {
            const unsigned expected[] = {7, 6, 2, 1, 8, 9};
            assert(place == expected[gp] && layout.gp == gp + 1);
            assert(layout.fp == fp && layout.stack == stack);
        } else {
            assert(place == ARG_STACK + stack && layout.stack == stack + 1);
            assert(layout.gp == gp && layout.fp == fp);
        }
        unsigned next = scalar_arg_place(&layout, nondet_size_t() != 0);
        assert(next != place && next < ARG_STACK + 64);
        assert(layout.gp <= SYSV_GPRS && layout.fp <= SYSV_SSE);
    }
}

static void scalar_argument_spans(void) {
    size_t first = nondet_size_t(), second = nondet_size_t(), third = nondet_size_t();
    size_t index = nondet_size_t();
    if (!first || !second || !third || first > 64 || second > 64 - first ||
        third > 64 - first - second || index >= first + second + third) return;
    unsigned relative = (unsigned)index;
    if (scalar_arg_span((unsigned)first, &relative)) {
        assert(index < first && relative == index);
    } else if (scalar_arg_span((unsigned)second, &relative)) {
        assert(index >= first && index < first + second && first + relative == index);
    } else {
        assert(index >= first + second);
        assert(scalar_arg_span((unsigned)third, &relative));
        assert(relative < third && first + second + relative == index);
    }
}

static void aggregate_result_fields(void) {
    size_t offset = nondet_size_t(), bytes = nondet_size_t(), index = nondet_size_t();
    if (offset > UINT32_MAX || bytes > UINT32_MAX || index > UINT32_MAX) return;
    if (!scalar_result_field((unsigned)offset, (unsigned)bytes, (unsigned)index)) return;
    assert(offset < SCALAR_AGGREGATE_BYTES && offset + bytes <= SCALAR_AGGREGATE_BYTES);
    assert(index < SCALAR_AGGREGATE_BYTES);
    assert(offset / 8 < 2 && offset % bytes == 0);
    unsigned shift = scalar_field_shift((unsigned)offset);
    assert(shift < 64 && shift + bytes * 8 <= 64);
    uint64_t value = nondet_uint64_t(), other = nondet_uint64_t();
    uint64_t mask = bytes == 8 ? UINT64_MAX : (UINT64_C(1) << (bytes * 8)) - 1;
    uint64_t positioned = mask << shift;
    uint64_t packed = (other & ~positioned) | ((value & mask) << shift);
    assert(((packed >> shift) & mask) == (value & mask));
    assert((packed & ~positioned) == (other & ~positioned));
    size_t byte = nondet_size_t();
    if (byte < bytes) {
        assert(offset + byte < SCALAR_AGGREGATE_BYTES);
        assert((offset + byte) / 8 == offset / 8);
    }
}

static void memory_result_bounds(void) {
    size_t args = nondet_size_t(), bytes = nondet_size_t(), slots = nondet_size_t();
    size_t offset = nondet_size_t(), width = nondet_size_t(), index = nondet_size_t();
    if (args > MAX_STACK / 2 - 16 || bytes <= SCALAR_AGGREGATE_BYTES || bytes > MAX_STACK / 2 ||
        slots > MAX_STACK / SLOT_SIZE || offset > UINT32_MAX || width > UINT32_MAX || index > UINT32_MAX)
        return;
    size_t start = scalar_outgoing_size(args), reserve = start + scalar_outgoing_size(bytes);
    assert(start >= args && reserve <= MAX_STACK && reserve % 16 == 0);
    if (scalar_memory_field((unsigned)bytes, (unsigned)slots, (unsigned)offset, (unsigned)width, (unsigned)index)) {
        assert(index < slots && offset + width <= bytes);
        assert(start + offset >= args && start + offset + width <= reserve);
    }
}

static void typed_argument_packet(void) {
    size_t count = nondet_size_t(), i = nondet_size_t(), j = nondet_size_t();
    if (count > 64) return;
    size_t bytes = typed_argument_bytes(count);
    assert(bytes >= typed_argument_offset(count) && bytes % 16 == 0 && bytes <= 512);
    if (i < count) {
        size_t at = typed_argument_offset(i);
        assert(at + 8 <= bytes && at % 8 == 0);
        if (i < j && j < count) assert(at + 8 <= typed_argument_offset(j));
    }
}

static void compact_call_bound(void) {
    size_t words = nondet_size_t(), index = nondet_size_t();
    if (words <= MAX_STACK / 8) {
        size_t reserve = scalar_outgoing_size(words * 8);
        assert(reserve >= words * 8 && reserve <= words * 8 + 8 && reserve % 16 == 0);
        if (index < words) assert(index * 8 + 8 <= reserve);
    }
    size_t spills = nondet_size_t(), actual = nondet_size_t();
    size_t saved = nondet_size_t(), state = nondet_size_t();
    bool base = nondet_size_t() != 0;
    if (spills <= MAX_STACK / 8 && actual <= spills && saved <= 3 && state <= 1 && (base || !actual)) {
        unsigned odd = (unsigned)((saved + state) & 1);
        size_t frame = scalar_aligned_frame(actual * 8, base, odd);
        size_t stack = frame + 8 * (1 + (size_t)base + state + saved);
        size_t budget = compact_call_frame(spills, (unsigned)saved);
        assert(frame >= actual * 8 && frame < actual * 8 + 16);
        assert(stack + FRAME_RESERVE <= budget);
    }
}

static void print_buffer_bound(void) {
    size_t capacity = nondet_size_t(), used = nondet_size_t(), incoming = nondet_size_t();
    bool fits = span_fits(capacity, used, incoming);
    if (fits) {
        assert(used <= capacity && incoming <= capacity - used);
        assert(used + incoming <= capacity);
        size_t byte = nondet_size_t();
        if (byte < incoming) assert(used + byte < capacity);
    } else if (used <= capacity) {
        assert(incoming > capacity - used);
        assert(span_fits(capacity, 0, incoming) == (incoming <= capacity));
    }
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
    scalar_argument_layout();
    scalar_argument_spans();
    aggregate_result_fields();
    memory_result_bounds();
    typed_argument_packet();
    compact_call_bound();
    packed_bound();
    dynamic_slice_bound();
    text_bound();
    affix_bound();
    print_buffer_bound();
    return 0;
}
