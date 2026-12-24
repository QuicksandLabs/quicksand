#ifndef QS_LIST_LOAN_H
#define QS_LIST_LOAN_H

#include <stdbool.h>
#include <limits.h>

/* Only distinct proven absolute positions establish that a replacement
 * preserves a borrowed element. Unknown positions conservatively overlap. */
static inline bool list_loan_survives_store(int borrowed, int written) {
    return borrowed >= 0 && written >= 0 && borrowed != written;
}


/* On successful insertion, an absolute position moves by one only if
 * the inserted cell precedes it. Unknown positions remain unknown. */
static inline int list_loan_after_insert(int borrowed, int inserted) {
    if (borrowed < 0 || inserted < 0 || borrowed == INT_MAX) return -1;
    return borrowed + (inserted <= borrowed);
}

/* Only a proven disjoint removal preserves an absolute position.
 * A selected or unknown removal needs independent owner analysis. */
static inline int list_loan_after_distinct_remove(int borrowed, int removed) {
    if (!list_loan_survives_store(borrowed, removed)) return -1;
    return borrowed - (removed < borrowed);
}

#endif
