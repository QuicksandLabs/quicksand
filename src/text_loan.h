#ifndef QS_TEXT_LOAN_H
#define QS_TEXT_LOAN_H

#include <stdbool.h>

static inline void text_loan_rewinds(int *rewind, int operations) {
    for (int j = 1; j <= operations; ++j)
        if (rewind[j - 1] > rewind[j]) rewind[j] = rewind[j - 1];
    for (int j = operations; j >= 0; --j)
        if (rewind[j] > j) rewind[j] = rewind[rewind[j]];
}

static inline bool text_loan_interval(int first, int last, int write, int drop,
                                      int rewind_write, int rewind_use) {
    return write > 0 && write < first && first <= last &&
           (!drop || drop > last) && rewind_write < first &&
           (!drop || rewind_use < drop);
}

/* A packed scalar alias also rules out backing-store mutation, including
 * operations that may reallocate the cells, while its address is live. */
static inline bool packed_loan_interval(int first, int last, int write, int drop, int mutation) {
    return text_loan_interval(first, last, write, drop, 0, 0) && mutation < first;
}

#endif
