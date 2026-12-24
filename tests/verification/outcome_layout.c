#include "outcome_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    // Two different concrete nominal payloads and an unrelated builtin
    // panic. The destination declares the alternatives in a different order.
    Type a = 256 + nondet_unsigned() % 2048;
    Type b = 256 + nondet_unsigned() % 2048;
    __ESBMC_assume(a != b);
    OutcomeAlternative left = {.payload = a, .family = ERROR};
    OutcomeAlternative right = {.payload = b, .family = ERROR};
    OutcomeAlternative panic = {.builtin = P_INDEX, .family = PANIC};
    OutcomeAlternative source_items[] = {left, panic, right};
    OutcomeAlternative destination_items[] = {right, left, panic};
    OutcomeRow source = {source_items, 3}, destination = {destination_items, 3};
    unsigned which = nondet_unsigned() % 3;
    OutcomeAlternative item = source_items[which], decoded;
    uint16_t tag, mapped;
    assert(outcome_row_tag(source, item, &tag));
    assert(outcome_row_alternative(source, tag, &decoded));
    assert(outcome_identity(item, decoded));
    assert(outcome_remap(source, destination, tag, &mapped));
    assert(outcome_row_alternative(destination, mapped, &decoded));
    assert(outcome_identity(item, decoded));
    if (which == 0) assert(tag == OUTCOME_ERROR_TAG && mapped == OUTCOME_ERROR_TAG+1);
    else if (which == 2) assert(tag == OUTCOME_ERROR_TAG+1 && mapped == OUTCOME_ERROR_TAG);
    else assert(tag == OUTCOME_PANIC_TAG && mapped == tag);
    assert(outcome_remap(source, source, tag, &mapped) && mapped == tag);
    assert(outcome_remap(source, destination, OUTCOME_OK_TAG, &mapped) && mapped == OUTCOME_OK_TAG);
    assert(outcome_remap(source, destination, OUTCOME_NONE_TAG, &mapped) && mapped == OUTCOME_NONE_TAG);
    OutcomeRow omitted = {destination_items, 1};
    if (which == 2) assert(outcome_remap(source, omitted, tag, &mapped));
    else assert(!outcome_remap(source, omitted, tag, &mapped));
    assert(!outcome_remap(source, destination, OUTCOME_ERROR_TAG+2, &mapped));
    OutcomeAlternative family_order[] = {panic, left, right};
    assert(outcome_row_same(source, (OutcomeRow){family_order, 3}));
    assert(!outcome_row_same(source, destination));
    assert(outcome_register_passthrough(source, source) == ERROR);
    assert(!outcome_register_passthrough(source, destination));
    assert(!outcome_register_passthrough(source, omitted));
    assert(outcome_register_passthrough(source, (OutcomeRow){family_order, 3}) == ERROR);

    unsigned width = 1u << (nondet_unsigned() % 4), offset = nondet_unsigned() % 9;
    if (outcome_register_cell(width, offset)) {
        uint64_t bits = ((uint64_t)nondet_unsigned() << 32) | nondet_unsigned();
        uint64_t mask = width == 8 ? UINT64_MAX : (UINT64_C(1) << (width*8)) - 1;
        uint64_t packed = (bits & mask) << (offset*8);
        assert((packed >> (offset*8)) == (bits & mask));
        unsigned other_width = 1u << (nondet_unsigned() % 4), other_offset = nondet_unsigned() % 9;
        if (outcome_register_cell(other_width, other_offset) &&
            (offset + width <= other_offset || other_offset + other_width <= offset)) {
            uint64_t other_mask = other_width == 8 ? UINT64_MAX : (UINT64_C(1) << (other_width*8)) - 1;
            uint64_t other_bits = ((uint64_t)nondet_unsigned() << 32) | nondet_unsigned();
            packed |= (other_bits & other_mask) << (other_offset*8);
            assert(((packed >> (offset*8)) & mask) == (bits & mask));
            assert(((packed >> (other_offset*8)) & other_mask) == (other_bits & other_mask));
        }
    }

    OutcomePayload success = {nondet_unsigned() % 65, 1u << (nondet_unsigned() % 5)};
    OutcomePayload error_a = {nondet_unsigned() % 65, 1u << (nondet_unsigned() % 5)};
    OutcomePayload error_b = {nondet_unsigned() % 65, 1u << (nondet_unsigned() % 5)};
    OutcomePayload failures = {0, 1};
    assert(outcome_payload_union(&failures, error_a));
    assert(outcome_payload_union(&failures, error_b));
    OutcomeLayout layout;
    assert(outcome_layout(success, failures, ERROR | PANIC | NONE, false, &layout));
    assert(layout.tag_bytes == 2 && layout.payload_offset >= 2);
    assert(layout.payload_offset % success.alignment == 0);
    assert(layout.payload_offset % error_a.alignment == 0);
    assert(layout.payload_offset % error_b.alignment == 0);
    assert(layout.bytes % layout.alignment == 0);
    assert(layout.payload_offset + success.bytes <= layout.bytes);
    assert(layout.payload_offset + error_a.bytes <= layout.bytes);
    assert(layout.payload_offset + error_b.bytes <= layout.bytes);
    uint32_t largest = success.bytes >= failures.bytes ? success.bytes : failures.bytes;
    assert(layout.payload_bytes == largest);
    assert(layout.bytes - layout.payload_offset - largest < layout.alignment);
    uint32_t reserved;
    assert(outcome_register_scratch(layout, &reserved));
    assert(reserved % 16 == 0 && reserved >= layout.bytes);
    assert(layout.payload_offset + 8 <= reserved);
    assert(outcome_layout((OutcomePayload){8,8}, (OutcomePayload){0,1}, NONE, true, &layout));
    assert(!layout.tag_bytes && layout.bytes == 8 && !layout.payload_offset);
    assert(outcome_layout((OutcomePayload){1,1}, (OutcomePayload){0,1}, NONE, false, &layout));
    assert(layout.tag_bytes == 1 && layout.bytes == 2 && layout.payload_offset == 1);
    assert(outcome_layout((OutcomePayload){16,8}, (OutcomePayload){32,8}, ERROR, false, &layout));
    assert(layout.tag_bytes == 2 && layout.bytes == 40 && layout.payload_offset == 8);
    assert(!outcome_layout((OutcomePayload){UINT32_MAX,8}, (OutcomePayload){0,1}, ERROR, false, &layout));

    uint32_t place = nondet_unsigned(), next = nondet_unsigned();
    unsigned cell, neighbour;
    bool owns = outcome_owned_cell(place, &cell);
    assert(owns == (place % 8 == 0 && place < 384));
    if (owns) {
        uint64_t status = tag | outcome_owned_bit(cell);
        assert(cell * 8 == place);
        assert((uint16_t)status == tag);
        assert(outcome_status_owned(status) == UINT64_C(1) << cell);
        assert(!outcome_status_owned(tag));
        if (outcome_owned_cell(next, &neighbour)) {
            uint64_t both = status | outcome_owned_bit(neighbour);
            assert((uint16_t)both == tag);
            assert((outcome_status_owned(both) >> cell) & 1);
            assert((outcome_status_owned(both) >> neighbour) & 1);
            assert((both == status) == (place == next));
        }
    }
    return 0;
}
