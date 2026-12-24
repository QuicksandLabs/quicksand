#include "text_loan.h"
#include <assert.h>

#ifndef LOAN_OPS
#define LOAN_OPS 5
#endif

extern unsigned nondet_unsigned(void);

int main(void) {
    // A one-origin aggregate result uses exactly its declared flattened
    // argument slot. Reject ambiguous, absent and out-of-range masks.
    uint64_t mask = ((uint64_t)nondet_unsigned() << 32) | nondet_unsigned();
    int base = (int)(nondet_unsigned() & INT_MAX);
    int count = (int)(nondet_unsigned() % 65);
    int slot = text_loan_single_slot(mask, base, count);
    if (slot) {
        assert(base > 0 && slot >= base && slot - base < count && slot - base < 64);
        assert(mask == (UINT64_C(1) << (slot - base)));
    } else if (mask && !(mask & (mask - 1))) {
        int bit = __builtin_ctzll(mask);
        assert(base <= 0 || bit >= count || base > INT_MAX - bit);
    }
    // With multiple possible origins, a local allocation always takes
    // precedence over an external loan as the graph representative.
    uint64_t local = ((uint64_t)nondet_unsigned() << 32) | nondet_unsigned();
    uint64_t external = (((uint64_t)nondet_unsigned() << 32) | nondet_unsigned()) & ~local;
    int preferred = text_loan_preferred_slot(mask, local, external, base, count);
    uint64_t valid = count >= 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
    uint64_t eligible = mask & local;
    if (!eligible) eligible = mask & external;
    if (preferred) {
        assert(base > 0 && preferred >= base && preferred - base < count && preferred - base < 64);
        assert(!(mask & ~valid));
        assert(eligible & (UINT64_C(1) << (preferred - base)));
        if (mask & local) assert(local & (UINT64_C(1) << (preferred - base)));
    } else if (base > 0 && count > 0 && !(mask & ~valid) && eligible) {
        int bit = __builtin_ctzll(eligible);
        assert(base > INT_MAX - bit);
    }
    // Two alternative owners may share one borrowed pointer/length only
    // when both owners are definitely live on every reachable input edge.
    unsigned char a0 = (unsigned char)(nondet_unsigned() % 3);
    unsigned char a1 = (unsigned char)(nondet_unsigned() % 3);
    unsigned char b0 = (unsigned char)(nondet_unsigned() % 3);
    unsigned char b1 = (unsigned char)(nondet_unsigned() % 3);
    unsigned char joined_a = 0, joined_b = 0;
    text_owner_flow_merge(&joined_a, a0);
    text_owner_flow_merge(&joined_a, a1);
    text_owner_flow_merge(&joined_b, b0);
    text_owner_flow_merge(&joined_b, b1);
    if (joined_a == 2 && joined_b == 2) {
        assert((!a0 || a0 == 2) && (!a1 || a1 == 2));
        assert((!b0 || b0 == 2) && (!b1 || b1 == 2));
        // Reachability is common to all owner analyses.
        if ((a0 != 0) == (b0 != 0) && (a1 != 0) == (b1 != 0)) {
            unsigned path = nondet_unsigned() % 2;
            unsigned choice = nondet_unsigned() % 2;
            if (path ? a1 : a0)
                assert((choice ? (path ? b1 : b0) : (path ? a1 : a0)) == 2);
        }
    }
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
    if (text_loan_iteration_interval(first, last, write, drop, closed[write], closed[last])) {
        assert(write > 0 && write < first && first <= last && last < closed[write]);
        assert(!drop || last < drop);
        // Every admitted explicit edge leaves the straight segment
        // uninterrupted. Independently traverse a bounded CFG, including
        // backedges, and check that a new generation and view definition
        // precede every read. The constructor/slot scans are separate.
        int jump[LOAN_OPS + 1] = {0};
        for (int k = 1; k <= LOAN_OPS; ++k) {
            int target = (int)(nondet_unsigned() % (LOAN_OPS + 1));
            if (target && text_loan_iteration_edge(write, last, k, target)) jump[k] = target;
        }
        int pc = 1;
        bool live = false, defined = false;
        for (int steps = 0; steps < 2 * LOAN_OPS + 1 && pc <= LOAN_OPS; ++steps) {
            if (pc == write) { live = true; defined = false; }
            if (pc == first) { assert(live); defined = true; }
            if (pc >= first && pc <= last) assert(live && defined);
            if (drop && pc == drop) live = false;
            pc = jump[pc] ? jump[pc] : pc + 1;
        }
    }
    int closing = text_loan_closing_position(last, closed[last]);
    assert(closing >= last && closing >= closed[last] && closing <= LOAN_OPS);
    if (write > 0 && write < first && first <= last && closed[write] < first &&
        drop >= first && drop <= last && closed[drop] < drop) {
        // A closed-region plan places the new destruction after the
        // last borrowed use and every loop backedge reaching that use.
        int deferred_drop = closing + 1;
        assert(text_loan_interval(first, last, write, deferred_drop, closed[write], closed[last]));
    }
    // Check the owner-generation selection against an independent
    // bounded scan of the complete event sequence.
    unsigned events[LOAN_OPS + 1] = {0};
    int active = 0, end = 0;
    bool blocked = false;
    for (int k = 1; k <= LOAN_OPS; ++k) {
        events[k] = nondet_unsigned() % 3; // no event, write, drop
        if (events[k])
            text_loan_owner_event(first, last, k, events[k] == 2, &active, &end, &blocked);
    }
    if (first > 0 && first <= last) {
        if (!blocked && text_loan_interval(first, last, active, end, closed[active], closed[last])) {
            assert(events[active] == 1);
            for (int k = active + 1; k <= last; ++k) assert(events[k] == 0);
            if (end) assert(events[end] != 0 && end > last);
        }
    }
    // Independently check all direct slice, piece-list and extracted-view
    // touches in the inclusive interval used for an original owner loan.
    unsigned uses[LOAN_OPS + 1] = {0};
    int earliest = 0, latest = 0;
    for (int k = 1; k <= LOAN_OPS; ++k) {
        uses[k] = nondet_unsigned() & 7;
        if (uses[k]) text_loan_note_use(k, &earliest, &latest);
    }
    for (int k = 1; k <= LOAN_OPS; ++k) {
        if (!uses[k]) continue;
        assert(earliest > 0 && earliest <= k && k <= latest);
        if (text_loan_interval(earliest, latest, write, drop, closed[write], closed[latest])) {
            assert(write < k);
            assert(!drop || k < drop);
        }
    }
    assert((earliest == 0 && latest == 0) ||
           (earliest > 0 && earliest <= latest && uses[earliest] && uses[latest]));
    int mutation = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    int use = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    if (packed_loan_interval(first, last, write, drop, mutation) && use >= first && use <= last) {
        assert(write < use);
        assert(!drop || use < drop);
        assert(mutation < first || mutation > last);
        assert(mutation != use);
    }
    // The compiler checks all writes against the completed read interval.
    // A final write after the last read cannot hide an earlier conflict.
    bool conflict = false;
    unsigned mutations = nondet_unsigned() & ((1u << LOAN_OPS) - 1u);
    for (int k = 1; k <= LOAN_OPS; ++k)
        if ((mutations >> (k - 1)) & 1u)
            conflict |= packed_loan_mutation_conflicts(first, last, k);
    if (!conflict && packed_loan_interval(first, last, write, drop, 0)) {
        for (int k = first; k <= last; ++k) {
            assert(k > 0 && k <= LOAN_OPS);
            assert(!(mutations & (1u << (k - 1))));
        }
    }
    int born = 1 + (int)(nondet_unsigned() % LOAN_OPS);
    int parent = 1 + (int)(nondet_unsigned() % LOAN_OPS);
    int child = 1 + (int)(nondet_unsigned() % LOAN_OPS);
    int first_read = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    int last_read = (int)(nondet_unsigned() % (LOAN_OPS + 1));
    if (header_read_alias_order(born, parent, born, child, child) &&
        header_read_alias_order(born, child, parent, first_read, last_read)) {
        assert(born < parent && parent < child);
        if (first_read) assert(born < first_read && first_read <= last_read);
    }
    int initial = 1 + (int)(nondet_unsigned() % 3);
    int first_view = initial + 1;
    int last_left = first_view + (int)(nondet_unsigned() % 3);
    int replacement = last_left + 1;
    int second_view = replacement + 1;
    int last_right = second_view + (int)(nondet_unsigned() % 3);
    int destruction = last_right + 1;
    int events_epoch[] = {initial,replacement,destruction};
    int active_left=0,end_left=0,active_right=0,end_right=0,aggregate=0,end_aggregate=0;
    bool blocked_left=false,blocked_right=false,blocked_aggregate=false;
    for (int j=0; j<3; ++j) {
        text_loan_owner_event(first_view,last_left,events_epoch[j],j==2,&active_left,&end_left,&blocked_left);
        text_loan_owner_event(second_view,last_right,events_epoch[j],j==2,&active_right,&end_right,&blocked_right);
        text_loan_owner_event(first_view,last_right,events_epoch[j],j==2,&aggregate,&end_aggregate,&blocked_aggregate);
    }
    assert(active_left==initial && end_left==replacement && !blocked_left);
    assert(active_right==replacement && end_right==destruction && !blocked_right);
    assert(text_loan_interval(first_view,last_left,active_left,end_left,0,0));
    assert(text_loan_interval(second_view,last_right,active_right,end_right,0,0));
    assert(blocked_aggregate);
    return 0;
}
