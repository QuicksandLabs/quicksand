#ifndef QS_LIST_LOAN_H
#define QS_LIST_LOAN_H

#include <stdbool.h>

/* Only distinct proven absolute positions establish that a replacement
 * preserves a borrowed element. Unknown positions conservatively overlap. */
static inline bool list_loan_survives_store(int borrowed, int written) {
    return borrowed >= 0 && written >= 0 && borrowed != written;
}

#endif
