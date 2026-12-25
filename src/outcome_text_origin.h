#ifndef QS_OUTCOME_TEXT_ORIGIN_H
#define QS_OUTCOME_TEXT_ORIGIN_H

#include <stdbool.h>
#include <stdint.h>

enum { OUTCOME_TEXT_STATIC = 1, OUTCOME_TEXT_OWNED = 2, OUTCOME_TEXT_UNKNOWN = 4 };

/* Compile-time successor lane for a whole binding's assignment. Zero
 * means an operation that does not change the origin. A transparent
 * assignment from the current lane also keeps that lane. */
static inline unsigned outcome_text_next_lane(unsigned lane, unsigned assignment) {
    return assignment == OUTCOME_TEXT_STATIC ? 0 : assignment == OUTCOME_TEXT_OWNED ? 1 : lane;
}

typedef struct {
    uint64_t literals, owners; // compiler fact sets, never emitted into a list
    bool unknown;
} HeaderOrigins;

typedef struct OutcomeTextSite {
    struct OutcomeTextSite *parent;
    HeaderOrigins *headers;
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
    if (!left->headers) left->headers = right->headers;
    else if (right->headers && left->headers != right->headers) {
        left->headers->literals |= right->headers->literals;
        left->headers->owners |= right->headers->owners;
        left->headers->unknown |= right->headers->unknown;
    }
    if (left->rank == right->rank) ++left->rank;
}

#endif
