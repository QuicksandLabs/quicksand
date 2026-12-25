#include "types.h"
#include "argument_layout.h"
#include "rest_pack_layout.h"
#include <assert.h>
#include "foreign.h"

#ifndef PACKET_SLOTS
#define PACKET_SLOTS 8
#endif

extern uint64_t nondet_uint64_t(void);

static uint64_t scalar_value(unsigned source, uint64_t dx, uint64_t cx, uint64_t other) {
    return source == 1 ? dx : source == 2 ? cx : other;
}

int main(void) {
    // The allocator and emitter share the same bounded mixed-rest layout.
    // Model one arbitrary accepted prefix extension, not actual x86 bytes.
    size_t capacity = nondet_uint64_t(), pack_width = nondet_uint64_t();
    size_t pack_saved, pack_frame;
    if (mixed_rest_pack_bytes(capacity, pack_width, &pack_saved, &pack_frame)) {
        assert(pack_width == 1 || pack_width == 2 || pack_width == 4 || pack_width == 8);
        assert(capacity * pack_width <= pack_saved && pack_saved % 8 == 0);
        assert(pack_saved - capacity * pack_width < 8 && pack_saved + 16 <= pack_frame);
        assert(pack_frame % 16 == 0 && pack_frame <= MAX_STACK);
        size_t used = nondet_uint64_t(), part = nondet_uint64_t();
        if (used <= capacity && part <= capacity - used) {
            assert(used + part <= capacity);
            assert(used * pack_width <= pack_saved);
            assert((used + part) * pack_width <= pack_saved);
            assert(part * pack_width <= pack_saved - used * pack_width);
        }
    }
    // A flattened field can extend an existing scalar/text/list packet at
    // any slot (including slot 63); invalid indices leave both masks intact.
    uint64_t before_text = nondet_uint64_t();
    uint64_t before_lists = nondet_uint64_t() & ~before_text;
    uint64_t leaf_text = before_text, leaf_lists = before_lists;
    unsigned leaf_slot = (unsigned)(nondet_uint64_t() & 127);
    PacketLeafKind kind = (PacketLeafKind)(nondet_uint64_t() & 3);
    bool added = packet_add_leaf(&leaf_text, &leaf_lists, leaf_slot, kind);
    bool valid_leaf = leaf_slot < 64 && kind <= PACKET_LIST &&
        !((before_text | before_lists) & (UINT64_C(1) << leaf_slot));
    assert(added == valid_leaf);
    if (added) {
        uint64_t bit = UINT64_C(1) << leaf_slot;
        assert(leaf_text == (before_text | (kind == PACKET_TEXT ? bit : 0)));
        assert(leaf_lists == (before_lists | (kind == PACKET_LIST ? bit : 0)));
        assert(!(leaf_text & leaf_lists));
    } else assert(leaf_text == before_text && leaf_lists == before_lists);
    uint64_t mask = nondet_uint64_t() & ((UINT64_C(1) << PACKET_SLOTS) - 1);
    uint64_t fixed = nondet_uint64_t() & mask;
    uint64_t text = nondet_uint64_t() & ~mask & ((UINT64_C(1) << PACKET_SLOTS) - 1);
    uint64_t pairs = typed_argument_pair_mask(mask, fixed, text);
    assert((pairs & fixed) == 0);
    assert((pairs & text) == text);
    assert((pairs & mask) == (mask & ~fixed));
    assert(typed_argument_packet_word(pairs, PACKET_SLOTS) + (size_t)__builtin_popcountll(fixed) ==
           typed_argument_packet_word(mask | text, PACKET_SLOTS));
    size_t words = 0;
    for (size_t j = 0; j <= PACKET_SLOTS; ++j) {
        assert(typed_argument_packet_word(mask, j) == words);
        assert(typed_argument_packet_offset(mask, j) == 8 * words);
        if (j < PACKET_SLOTS) words += 1 + ((mask >> j) & 1);
    }
    size_t bytes = typed_argument_packet_bytes(mask, PACKET_SLOTS);
    assert(bytes >= words * 8 && bytes <= words * 8 + 8 && bytes % 16 == 0);
    // A returned flat product occupies only native words after the
    // argument packet, with disjoint aligned outgoing storage even
    // when the arguments can be addressed directly (no argument copy).
    size_t argument_bytes = (nondet_uint64_t() & 1) ? bytes : 0;
    size_t result_slots = (size_t)(nondet_uint64_t() % 65);
    uint64_t result_pairs = nondet_uint64_t();
    if (result_slots < 64) result_pairs &= (UINT64_C(1) << result_slots) - 1;
    size_t reserved = argument_bytes + typed_argument_packet_bytes(result_pairs, result_slots);
    assert(reserved >= argument_bytes && reserved % 16 == 0);
    assert(reserved <= typed_argument_bytes(128 + 128));
    size_t result_slot = (size_t)(nondet_uint64_t() % 64);
    if (result_slot < result_slots) {
        size_t offset = argument_bytes + typed_argument_packet_offset(result_pairs, result_slot);
        size_t width = sizeof(uint64_t) * (1 + ((result_pairs >> result_slot) & 1));
        assert(offset >= argument_bytes && offset + width <= reserved);
        assert(offset % sizeof(uint64_t) == 0);
        assert(offset + width == argument_bytes + typed_argument_packet_offset(result_pairs, result_slot + 1));
    }
    uint64_t product_text = nondet_uint64_t(), product_owned = nondet_uint64_t(), product_lists = nondet_uint64_t();
    unsigned product_count = (unsigned)(nondet_uint64_t() % 66);
    uint64_t other_text = (nondet_uint64_t() & 1) ? product_text : nondet_uint64_t();
    uint64_t other_owned = (nondet_uint64_t() & 1) ? product_owned : nondet_uint64_t();
    uint64_t other_lists = (nondet_uint64_t() & 1) ? product_lists : nondet_uint64_t();
    unsigned other_count = (nondet_uint64_t() & 1) ? product_count : (unsigned)(nondet_uint64_t() % 66);
    if (same_product_packet(product_text, product_owned, product_lists, product_count,
                            other_text, other_owned, other_lists, other_count)) {
        assert(product_count == other_count && product_count <= 64 && product_count != 0);
        assert(!(product_text & product_lists) && !(product_owned & ~product_text));
        assert(typed_argument_packet_bytes(product_lists, product_count) ==
               typed_argument_packet_bytes(other_lists, other_count));
        unsigned field = (unsigned)(nondet_uint64_t() % 64);
        if (field < product_count) {
            uint64_t bit = UINT64_C(1) << field;
            assert((product_owned & bit) == (other_owned & bit));
            assert((product_text & bit) == (other_text & bit));
            assert((product_lists & bit) == (other_lists & bit));
            assert(typed_argument_packet_offset(product_lists, field) ==
                   typed_argument_packet_offset(other_lists, field));
        }
    }
    uint64_t high = UINT64_C(1) << 63;
    assert(typed_argument_packet_word(high, 63) == 63);
    assert(typed_argument_packet_word(high, 64) == 65);
    assert(typed_argument_packet_offset(high, 64) == 520);
    unsigned start = (unsigned)(nondet_uint64_t() & 127);
    unsigned amount = (unsigned)(nondet_uint64_t() & 127);
    bool intersects = false;
    for (unsigned j = 1; j <= PACKET_SLOTS; ++j)
        if (start && j >= start && j - start < amount && (mask & (UINT64_C(1) << (j - 1)))) intersects = true;
    assert(packet_mask_has_range(mask, start, amount) == intersects);
    assert(packet_mask_has_range(high, 64, 1));
    assert(!packet_mask_has_range(high, 1, 63));
    int first = (int)(nondet_uint64_t() & 65535);
    int count = (int)(nondet_uint64_t() & 65535);
    int owner = (int)(nondet_uint64_t() & 65535);
    assert(packet_writes_slot(first, count, owner) ==
           (first != 0 && owner >= first && owner < first + count));
    unsigned dx_source = (unsigned)(nondet_uint64_t() & 3);
    unsigned cx_source = (unsigned)(nondet_uint64_t() & 3);
    uint64_t dx = nondet_uint64_t(), cx = nondet_uint64_t();
    uint64_t dx_other = nondet_uint64_t(), cx_other = nondet_uint64_t();
    uint64_t expected_dx = scalar_value(dx_source, dx, cx, dx_other);
    uint64_t expected_cx = scalar_value(cx_source, dx, cx, cx_other);
    PacketScalarOrder order = packet_scalar_order(dx_source, cx_source, 1, 2);
    if (order == SCALAR_SWAP) {
        uint64_t temp = scalar_value(dx_source, dx, cx, dx_other);
        cx = scalar_value(cx_source, dx, cx, cx_other);
        dx = temp;
    } else if (order == SCALAR_CX_FIRST) {
        cx = scalar_value(cx_source, dx, cx, cx_other);
        dx = scalar_value(dx_source, dx, cx, dx_other);
    } else {
        dx = scalar_value(dx_source, dx, cx, dx_other);
        cx = scalar_value(cx_source, dx, cx, cx_other);
    }
    assert(dx == expected_dx && cx == expected_cx);
    unsigned first_target = (unsigned)(nondet_uint64_t() & 3);
    unsigned second_target = (unsigned)(nondet_uint64_t() & 3);
    uint64_t words_in[4] = {0, nondet_uint64_t(), nondet_uint64_t(), nondet_uint64_t()};
    uint64_t first_value = words_in[1], second_value = words_in[2];
    if (!first_target || !second_target || first_target != second_target) {
        order = packet_register_order(first_target, second_target, 1, 2);
        if (order == SCALAR_SWAP) {
            uint64_t temp = words_in[1];
            words_in[1] = words_in[2];
            words_in[2] = temp;
        } else if (order == SCALAR_CX_FIRST) {
            words_in[second_target] = words_in[2];
            words_in[first_target] = words_in[1];
        } else {
            if (first_target) words_in[first_target] = words_in[1];
            if (second_target) words_in[second_target] = words_in[2];
        }
        if (first_target) assert(words_in[first_target] == first_value);
        if (second_target) assert(words_in[second_target] == second_value);
    }
    unsigned saved = (unsigned)(nondet_uint64_t() & 3);
    bool register_result = (nondet_uint64_t() & 1) != 0;
    unsigned save_bytes = (3 + saved - register_result) * 8;
    unsigned pad = typed_frame_padding(saved, register_result);
    assert(pad == 0 || pad == 8);
    assert((8 + save_bytes + pad) % 16 == 0);
    // Externally spilled register/stack cells precede native word inputs
    // and results. Check the exact production reserve for all supported
    // packet sizes and both kinds of indexed accesses.
    unsigned input_count = (unsigned)(nondet_uint64_t() % 65);
    unsigned result_count = (unsigned)(nondet_uint64_t() % 65);
    size_t reserve = native_outcome_export_reserve(input_count + result_count);
    size_t argument_end = sizeof(ForeignFrame) + typed_argument_offset(input_count);
    size_t result_end = argument_end + typed_argument_offset(result_count);
    assert(reserve == sizeof(ForeignFrame) + typed_argument_bytes(input_count + result_count));
    assert(reserve >= result_end && reserve - result_end < 16);
    assert(reserve % 16 == 8);
    unsigned input_index = (unsigned)(nondet_uint64_t() % 65);
    unsigned result_index = (unsigned)(nondet_uint64_t() % 65);
    if (input_index < input_count) {
        size_t at = sizeof(ForeignFrame) + typed_argument_offset(input_index);
        assert(at >= sizeof(ForeignFrame) && at + sizeof(uint64_t) <= argument_end);
    }
    if (result_index < result_count) {
        size_t at = argument_end + typed_argument_offset(result_index);
        assert(at >= argument_end && at + sizeof(uint64_t) <= result_end);
    }
    unsigned tails = (unsigned)(nondet_uint64_t() % 65) + 1;
    size_t exchange = word_tail_bytes(tails) - 2 * FRAME_RESERVE;
    assert(exchange % 16 == 0);
    assert(exchange >= (tails - 1) * sizeof(uint64_t));
    assert(exchange - (tails - 1) * sizeof(uint64_t) < 16);
    assert(word_tail_bytes(tails) < tail_bytes(tails));
    assert(native_outcome_tail_bytes(tails) == exchange + 2 * FRAME_RESERVE + 16);
    assert(native_outcome_tail_bytes(tails) % 16 == 0);
    assert(native_outcome_tail_bytes(tails) < tail_bytes(tails));
    unsigned edge_args = (unsigned)(nondet_uint64_t() % 65);
    unsigned arg_index = (unsigned)(nondet_uint64_t() % 65);
    if (edge_args < tails && arg_index < edge_args)
        assert(typed_argument_offset(arg_index) + sizeof(uint64_t) <= exchange);
    return 0;
}
