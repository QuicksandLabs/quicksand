#include "../../runtime/cleanup_order.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);

static bool same_origin(Diagnostic a, Diagnostic b) {
    return a.tag == b.tag && a.problem == b.problem && a.line == b.line && a.reason.address == b.reason.address;
}

static ReasonPayload discarded;
static unsigned drops;

static void record_drop(const ReasonPayload *reason) {
    discarded = *reason;
    ++drops;
}

int main(void) {
    unsigned char data[3];
    unsigned first = nondet_unsigned(), second = nondet_unsigned(), last = nondet_unsigned();
    __ESBMC_assume(first == NONE || first == ERROR || first == PANIC);
    __ESBMC_assume(second == OK || second == NONE || second == ERROR || second == PANIC);
    __ESBMC_assume(last == NONE || last == ERROR || last == PANIC);
    Diagnostic original = {.tag = first, .line = 7, .problem = E_CUSTOM,
                           .more = nondet_bool(), .reason = {.address = data, .form = REASON_NATIVE}};
    Diagnostic prior = {.tag = second, .line = 8, .problem = E_CUSTOM,
                        .more = nondet_bool(), .reason = {.address = data + 1, .form = REASON_NATIVE}};
    Diagnostic failure = {.tag = last, .line = 9, .problem = P_CUSTOM,
                          .more = nondet_bool(), .reason = {.address = data + 2, .form = REASON_NATIVE}};
    Diagnostic primary = original, secondary = prior;
    merge_cleanup_diagnostic(&primary, &secondary, &failure, (int)last, record_drop);
    assert(drops <= 1);
    bool drop = drops != 0;
    if (first != PANIC && last == PANIC) {
        assert(same_origin(primary, failure));
        assert(same_origin(secondary, original));
        assert(secondary.more == (original.more || failure.more || second != OK));
        assert(drop == (second != OK));
        if (drop) assert(discarded.address == prior.reason.address);
    } else {
        assert(same_origin(primary, original) && primary.more == original.more);
        if (second != OK) {
            assert(same_origin(secondary, prior) && secondary.more);
            assert(drop && discarded.address == failure.reason.address);
        } else {
            assert(same_origin(secondary, failure) && secondary.more == failure.more);
            assert(!drop);
        }
    }
    if (drop) {
        assert(discarded.address != primary.reason.address);
        assert(discarded.address != secondary.reason.address);
    }
}
