#ifndef QS_STATIC_LOAN_REGION_H
#define QS_STATIC_LOAN_REGION_H

#include <stdbool.h>
#include <stddef.h>

/* Lexical interior excludes formation and final destruction. A normal
 * branch must not create a loan without executing its formation. When
 * destruction is postponed, explicit control edges must not cross the
 * old-drop-to-new-drop interior boundary in either direction. */
static inline bool loan_region_inside(size_t first, size_t last, size_t pc) {
    return pc > first && pc < last;
}

static inline bool loan_region_external_entry(size_t first, size_t last, size_t from, size_t to) {
    return loan_region_inside(first, last, to) && (from < first || from >= last);
}

static inline bool loan_drop_edge_closed(size_t first, size_t last, size_t from, size_t to) {
    return loan_region_inside(first, last, from) == loan_region_inside(first, last, to);
}

#endif
