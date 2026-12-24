#ifndef QS_OUTCOME_TEXT_ORIGIN_H
#define QS_OUTCOME_TEXT_ORIGIN_H

enum { OUTCOME_TEXT_STATIC = 1, OUTCOME_TEXT_OWNED = 2, OUTCOME_TEXT_UNKNOWN = 4 };

typedef struct OutcomeTextSite {
    struct OutcomeTextSite *parent;
    unsigned kinds, rank;
} OutcomeTextSite;

static inline OutcomeTextSite *outcome_text_root(OutcomeTextSite *site) {
    if (!site->parent) site->parent = site;
    while (site->parent != site) {
        site->parent = site->parent->parent;
        site = site->parent;
    }
    return site;
}

static inline void link_outcome_text(OutcomeTextSite *left, OutcomeTextSite *right) {
    left = outcome_text_root(left);
    right = outcome_text_root(right);
    if (left == right) return;
    if (left->rank < right->rank) {
        OutcomeTextSite *swap = left;
        left = right;
        right = swap;
    }
    right->parent = left;
    left->kinds |= right->kinds;
    if (left->rank == right->rank) ++left->rank;
}

#endif
