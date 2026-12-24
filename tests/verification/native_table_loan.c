#include "static_loan_region.h"
#include <assert.h>

extern size_t nondet_size_t(void);
extern bool nondet_bool(void);

int main(void) {
    size_t first = nondet_size_t(), last = nondet_size_t();
    __ESBMC_assume(first < last && last <= 8);
    size_t pc = first + 1;
    for (unsigned step = 0; step < 8 && pc < last; ++step) {
        assert(loan_region_inside(first, last, pc));
        size_t next;
        if (nondet_bool()) {
            next = nondet_size_t();
            __ESBMC_assume(next <= 8 && loan_drop_edge_closed(first, last, pc, next));
            assert(loan_region_inside(first, last, next));
        } else {
            next = pc + 1;
            assert(next == last || loan_region_inside(first, last, next));
        }
        pc = next;
    }
    // An explicit incoming edge cannot skip formation.
    size_t from = nondet_size_t(), to = nondet_size_t();
    __ESBMC_assume(from <= 8 && to <= 8 && !loan_region_external_entry(first, last, from, to));
    if (loan_region_inside(first, last, to)) assert(from >= first && from < last);
    // A branch outside the common lexical envelope cannot enter the
    // interior of any contained member. The compiler may skip its
    // per-member edge tests only under this containment condition.
    size_t born = nondet_size_t(), died = nondet_size_t(), target = nondet_size_t();
    __ESBMC_assume(first <= born && born < died && died <= last && target <= 8);
    if (!loan_region_inside(first, last, target))
        assert(!loan_region_inside(born, died, target));
}
