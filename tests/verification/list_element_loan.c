#include "../../src/list_loan.h"
#include <assert.h>
#include <stdint.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    unsigned length = 1 + nondet_unsigned() % 4;
    unsigned actual_borrow = nondet_unsigned() % length;
    unsigned actual_write = nondet_unsigned() % length;
    bool known_borrow = nondet_unsigned() % 2, known_write = nondet_unsigned() % 2;
    int borrowed = known_borrow ? (int)actual_borrow : -1;
    int written = known_write ? (int)actual_write : -1;
    bool completes = nondet_unsigned() % 2;
    uint32_t cells[4] = {10,11,12,13};
    uint32_t initial = cells[actual_borrow];
    bool valid = true;
    if (completes) {
        cells[actual_write] = 99;
        valid = list_loan_survives_store(borrowed, written);
    }
    if (valid) assert(cells[actual_borrow] == initial);
    if (completes && known_borrow && known_write)
        assert(valid == (actual_borrow != actual_write));
    if (completes && (!known_borrow || !known_write)) assert(!valid);
    if (!completes) assert(valid);
    uint32_t inserted_cells[5] = {10,11,12,13,14};
    unsigned insertion = nondet_unsigned() % (length + 1);
    int inserted = known_write ? (int)insertion : -1;
    for (unsigned j = length; j > insertion; --j) inserted_cells[j] = inserted_cells[j-1];
    inserted_cells[insertion] = 99;
    int shifted = list_loan_after_insert(borrowed, inserted);
    if (shifted >= 0) {
        assert((unsigned)shifted <= length);
        assert(inserted_cells[shifted] == initial);
    }
    if (known_borrow && known_write) assert(shifted >= 0);
    uint32_t removed_cells[4] = {10,11,12,13};
    for (unsigned j = actual_write; j + 1 < length; ++j) removed_cells[j] = removed_cells[j+1];
    shifted = list_loan_after_distinct_remove(borrowed, written);
    if (shifted >= 0) {
        assert((unsigned)shifted < length - 1);
        assert(removed_cells[shifted] == initial);
    }
    if (known_borrow && known_write) assert((shifted >= 0) == (actual_borrow != actual_write));
    return 0;
}
