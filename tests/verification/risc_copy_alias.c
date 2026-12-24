#include "risc_copy_alias.h"
#include "text_loan.h"
#include <assert.h>
#include <stdint.h>

extern uint32_t nondet_uint32_t(void);

#ifndef ALIAS_PCS
#define ALIAS_PCS 5
#endif

/* Verify every edge of an arbitrary small instruction graph. The Lean
 * no-return lemma extends this local edge property to traces of any length. */
int main(void) {
    int definition = 1 + (int)(nondet_uint32_t() % ALIAS_PCS);
    int copy = 1 + (int)(nondet_uint32_t() % ALIAS_PCS);
    bool formal = (nondet_uint32_t() & 1) != 0;
    unsigned writes = nondet_uint32_t() & 3;
    int jump[ALIAS_PCS + 1] = {0}, rewind[ALIAS_PCS + 1] = {0};
    for (int pc = 1; pc <= ALIAS_PCS; ++pc) {
        jump[pc] = (int)(nondet_uint32_t() % (ALIAS_PCS + 1));
        if (jump[pc] && jump[pc] <= pc) rewind[jump[pc]] = pc;
    }
    text_loan_rewinds(rewind, ALIAS_PCS);
    bool alias = risc_immutable_root(writes, formal, definition, copy, rewind[definition]);
    if (!alias) return 0;
    assert(writes == 1);
    if (!formal) {
        assert(definition < copy);
        // Select an arbitrary edge, rather than solving a duplicate
        // assertion for every concrete PC in the bounded graph.
        int pc = 1 + (int)(nondet_uint32_t() % ALIAS_PCS);
        if (pc >= definition) {
            assert(!jump[pc] || jump[pc] > definition);
            assert(pc + 1 > definition);
        }
    }
    return 0;
}
