#include "outcome_text.h"

static unsigned char *independent_text(State *s, const unsigned char *text, size_t length, size_t width) {
    Allocation *fresh = acquire(s, TEXT_PREFIX + (length + 1) * width);
    if (!fresh) return NULL;
    unsigned char *end = fresh->data + TEXT_PREFIX + length * width;
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    move_bytes(fresh->data + TEXT_PREFIX, text, length * width);
    end[0] = end[width - 1] = 0;
    return fresh->data;
}

void rt_outcome_release(uint64_t *status) {
    release_outcome_cells((const unsigned char *)(status + 1), outcome_status_owned(*status));
    *status = OUTCOME_OK_TAG;
}

int rt_outcome_take_text(State *s, uint64_t *status, Value *slot, unsigned cell) {
    const Allocation *owner = slot->owner;
    unsigned char *header = owner || slot->length ? data(*slot) - TEXT_PREFIX : NULL;
    if (owner && (header != owner->data || (owner->extent & STACK_ALLOCATION))) {
        header = independent_text(s, data(*slot), (size_t)slot->length, (size_t)slot->stride);
        if (!header) {
            rt_outcome_release(status);
            return failure(s, E_MEMORY);
        }
        release(*slot);
    }
    *slot = (Value){0};
    if (owner) *status |= outcome_owned_bit(cell);
    __builtin_memcpy((unsigned char *)(status + 1) + cell * OUTCOME_CELL, &header, sizeof(header));
    return OK;
}

void rt_outcome_give_text(uint64_t *status, Value *dst, unsigned cell, unsigned width) {
    unsigned char *header = outcome_cell((const unsigned char *)(status + 1), cell);
    uint64_t owned = *status & outcome_owned_bit(cell);
    *status ^= owned;
    replace(dst, (Value){.bits = (uintptr_t)whole_text_chars(header), .owner = owned ? whole_text_owner(header) : NULL,
                         .length = (int64_t)whole_text_length(header), .stride = width});
}
