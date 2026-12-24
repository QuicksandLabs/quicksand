#include "outcome_text.h"

typedef struct {
    uintptr_t storage;
    uint64_t length;
} OutcomeList;

_Static_assert(sizeof(OutcomeList) == 2 * OUTCOME_CELL, "list failure payload layout");

static inline size_t list_step(unsigned place, unsigned type) {
    return place & OUTCOME_ROWS ? 1 : element_bytes(element(instruction_type(type)));
}

static inline size_t list_prefix(unsigned place, size_t step) {
    return place & OUTCOME_ROWS || step == sizeof(Value) ? MANAGED_PREFIX : 0;
}

static inline OutcomeList *list_cells(uint64_t *status, unsigned place) {
    return (OutcomeList *)(void *)(status + 1 + (place & ~(unsigned)OUTCOME_ROWS));
}

int rt_outcome_take_list(State *s, uint64_t *status, Value *slot, unsigned place, unsigned type) {
    size_t step = list_step(place, type), prefix = list_prefix(place, step);
    Allocation *owner = slot->owner;
    bool independent = owner ? !(owner->extent & STACK_ALLOCATION) && data(*slot) == owner->data + prefix &&
                               slot->stride == (int64_t)step : !slot->length;
    if (!independent) {
        if (place & OUTCOME_ROWS ? rt_rows_clone(s, slot, slot) :
                                   duplicate(s, slot, *slot, (size_t)slot->length, instruction_type(type))) {
            rt_outcome_release(status);
            return ERROR;
        }
        owner = slot->owner;
    }
    *list_cells(status, place) = (OutcomeList){owner ? (uintptr_t)owner->data : (uintptr_t)slot->bits, (uint64_t)slot->length};
    *slot = (Value){0};
    if (owner) *status |= outcome_owned_bit(place & ~(unsigned)OUTCOME_ROWS);
    return OK;
}

void rt_outcome_give_list(uint64_t *status, Value *dst, unsigned place, unsigned type) {
    size_t step = list_step(place, type);
    OutcomeList list = *list_cells(status, place);
    Value result = {.bits = list.storage, .length = (int64_t)list.length, .stride = (int64_t)step};
    uint64_t owned = *status & outcome_owned_bit(place & ~(unsigned)OUTCOME_ROWS);
    if (owned) {
        *status ^= owned;
        result.owner = whole_text_owner((const unsigned char *)list.storage);
        result.bits += list_prefix(place, step);
    }
    replace(dst, result);
}
