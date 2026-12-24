#include "text_loan.h"
#include <assert.h>

#ifndef LOAN_OPS
#define LOAN_OPS 5
#endif

extern unsigned nondet_unsigned(void);

/* Compare the compiler's forward meet with explicit possible states.
 * A branch or failure edge preserves the incoming possible state; the
 * ordinary edge applies the successful definition/destruction. */
static void forward_owner_edges(void) {
    unsigned char state[LOAN_OPS + 2] = {0}, possible[LOAN_OPS + 2] = {0};
    state[1] = possible[1] = 1;
    for (unsigned pc = 1; pc <= LOAN_OPS; ++pc) {
        assert(state[pc] == (possible[pc] & 1 ? 1 : possible[pc] & 2 ? 2 : 0));
        if (state[pc] == 2) assert(possible[pc] == 2);
        unsigned target = pc + 1 + nondet_unsigned() % (LOAN_OPS + 1 - pc);
        unsigned event = nondet_unsigned() % 3; // no event, definition, destruction
        unsigned edges = nondet_unsigned() % 4;
        if ((edges & 1) && state[pc]) {
            text_owner_flow_merge(&state[target], state[pc]);
            possible[target] |= possible[pc];
        }
        if ((edges & 2) && state[pc]) {
            unsigned char live = event == 1 ? 2 : event == 2 ? 1 : state[pc];
            unsigned char exact = possible[pc];
            if (event == 1) exact = 2;
            else if (event == 2) exact = 1;
            text_owner_flow_merge(&state[pc + 1], live);
            possible[pc + 1] |= exact;
        }
    }
    assert(state[LOAN_OPS + 1] ==
           (possible[LOAN_OPS + 1] & 1 ? 1 : possible[LOAN_OPS + 1] & 2 ? 2 : 0));
}

int main(void) {
    forward_owner_edges();
    return 0;
}
