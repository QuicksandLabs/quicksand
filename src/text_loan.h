#ifndef QS_TEXT_LOAN_H
#define QS_TEXT_LOAN_H

#include <stdbool.h>
#include <stdint.h>
#include <limits.h>

/* A one-origin result borrows precisely one flattened packet slot. An
 * absent, ambiguous or invalid bitmap cannot name a native owner home. */
static inline int text_loan_single_slot(uint64_t mask, int first, int count) {
    if (!mask || (mask & (mask - 1)) || first <= 0 || count <= 0) return 0;
    int bit = __builtin_ctzll(mask);
    if (bit >= count || first > INT_MAX - bit) return 0;
    return first + bit;
}

/* Choose a representative for the element-use graph. Every local origin
 * must still be independently proved; choosing an external representative
 * when a local origin exists could discard that local lifetime obligation. */
static inline int text_loan_preferred_slot(uint64_t sources, uint64_t local, uint64_t external,
                                          int first, int count) {
    if (first <= 0 || count <= 0) return 0;
    uint64_t valid = count >= 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
    if (sources & ~valid) return 0;
    uint64_t eligible = sources & local;
    if (!eligible) eligible = sources & external;
    if (!eligible) return 0;
    return text_loan_single_slot(UINT64_C(1) << __builtin_ctzll(eligible), first, count);
}

/* Definite owner liveness across a forward control-flow join.
 * 0 is unreachable, 1 may be dead, 2 is definitely live. */
static inline void text_owner_flow_merge(unsigned char *state, unsigned char incoming) {
    if (incoming && (!*state || incoming < *state)) *state = incoming;
}

static inline void text_loan_forward_reads(const int *targets, const bool *falls, const bool *uses,
                                           bool *reachable, int count) {
    reachable[count+1] = false;
    for (int pc = count; pc > 0; --pc)
        reachable[pc] = uses[pc] || (falls[pc] && reachable[pc+1]) ||
                        (targets[pc] && reachable[targets[pc]]);
}

static inline void text_loan_rewinds(int *rewind, int operations) {
    for (int j = 1; j <= operations; ++j)
        if (rewind[j - 1] > rewind[j]) rewind[j] = rewind[j - 1];
    for (int j = operations; j >= 0; --j)
        if (rewind[j] > j) rewind[j] = rewind[rewind[j]];
}

/* The instruction scan is in program order. The original slice, its
 * piece-list aliases and each derived element contribute to one owner
 * interval; dropping a descriptor is not a borrowed-data use. */
static inline void text_loan_note_use(int position, int *first, int *last) {
    if (!*first) *first = position;
    *last = position;
}

/* Last textual use and the end of a loop reaching that use must
 * both precede a deferred owner destruction. */
static inline int text_loan_closing_position(int last, int rewind_use) {
    return rewind_use > last ? rewind_use : last;
}

static inline bool text_loan_interval(int first, int last, int write, int drop,
                                      int rewind_write, int rewind_use) {
    return write > 0 && write < first && first <= last &&
           (!drop || drop > last) && rewind_write < first &&
           (!drop || rewind_use < drop);
}

/* A fresh owner and all uses finish inside one straight loop segment.
 * Actual definitions, reads and edge closure are verified separately. */
static inline bool text_loan_iteration_interval(int first, int last, int write, int drop,
                                                int rewind_write, int rewind_use) {
    return write > 0 && write < first && first <= last && (!drop || last < drop) &&
           last < rewind_write && rewind_use == rewind_write;
}

/* Explicit edges cannot enter past the owner definition or interrupt
 * the segment. A backedge to the definition itself begins a fresh loan. */
static inline bool text_loan_iteration_edge(int write, int last, int source, int target) {
    return !(write < target && target <= last) && !(write <= source && source <= last);
}

/* Select the exact lexical owner generation that covers a loan. A write
 * before formation may replace an earlier generation; after the last
 * use, either replacement or destruction closes the generation. No
 * owner event is allowed in the loan's closed use interval. */
static inline void text_loan_owner_event(int first, int last, int position, bool destruction,
                                         int *write, int *end, bool *blocked) {
    if (position < first) *write = destruction ? 0 : position;
    else if (position <= last) *blocked = true;
    else if (!*end) *end = position;
}

static inline bool header_read_alias_order(int origin, int definition, int parent, int first, int last) {
    return origin > 0 && definition >= origin &&
           (!parent ? definition == origin : parent >= origin && parent < definition) &&
           (!first || (definition < first && first <= last));
}

/* A packed scalar alias rules out backing-store mutation, including
 * operations that may reallocate the cells, only while its address is live.
 * Callers must examine every mutation, not just the final write. */
static inline bool packed_loan_mutation_conflicts(int first, int last, int mutation) {
    return first > 0 && mutation >= first && mutation <= last;
}

static inline bool packed_loan_interval(int first, int last, int write, int drop, int mutation) {
    return text_loan_interval(first, last, write, drop, 0, 0) &&
           !packed_loan_mutation_conflicts(first, last, mutation);
}

#endif
