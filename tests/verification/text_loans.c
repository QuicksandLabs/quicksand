#include "text_loan.h"
#include <assert.h>

#ifndef LOAN_OPS
#define LOAN_OPS 5
#endif

extern unsigned nondet_unsigned(void);

int main(void) {
    int edge[LOAN_OPS + 1] = {0}, closed[LOAN_OPS + 1] = {0};
    for (int j = 1; j <= LOAN_OPS; ++j) {
        unsigned target = nondet_unsigned();
        if (target < (unsigned)j) edge[target] = j;
    }
    for (int j = 0; j <= LOAN_OPS; ++j) closed[j] = edge[j];
    text_loan_rewinds(closed, LOAN_OPS);
    for (int j = 0; j <= LOAN_OPS; ++j) {
        int end = j;
        for (int k = 0; k <= LOAN_OPS; ++k)
            if (k <= end && edge[k] > end) end = edge[k];
        assert(closed[j] <= LOAN_OPS);
        assert((closed[j] > j ? closed[j] : j) == end);
    }
    int write = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    int first = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    int last = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    int drop = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    if (text_loan_interval(first, last, write, drop, closed[write], closed[last])) {
        assert(write > 0 && write < first && first <= last);
        assert(!drop || last < drop);
        for (int k = 0; k <= write; ++k) assert(edge[k] < first);
        if (drop)
            for (int k = 0; k <= last; ++k) assert(edge[k] < drop);
    }
    int mutation = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    int use = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    if (packed_loan_interval(first, last, write, drop, mutation) && use >= first && use <= last) {
        assert(write < use);
        assert(!drop || use < drop);
        assert(mutation < use);
    }
    return 0;
}
