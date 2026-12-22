#include "principal_outputs.h"
#include <assert.h>

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);

int main(void) {
    unsigned index = nondet_unsigned(), count = nondet_unsigned();
    uint64_t bit = named_output_bit(index);
    if (index < 64) assert(bit && (bit >> index) == 1);
    else assert(!bit);
    uint64_t mask = named_output_mask(count);
    if (count < 64) assert(mask + 1 == named_output_bit(count));
    else assert(mask == UINT64_MAX);
    assert((mask & bit) != 0 ? index < count && index < 64 : index >= count || index >= 64);
    uint64_t yes = nondet_uint64_t(), no = nondet_uint64_t();
    bool yes_complete = nondet_bool(), no_complete = nondet_bool();
    uint64_t joined = named_output_join(yes,no,yes_complete,no_complete);
    bool on_yes = (yes & bit) != 0, on_no = (no & bit) != 0;
    if (!yes_complete && !no_complete) assert(((joined & bit) != 0) == (on_yes && on_no));
    else if (!yes_complete) assert(((joined & bit) != 0) == on_yes);
    else if (!no_complete) assert(((joined & bit) != 0) == on_no);
    uint64_t missing = named_output_missing(joined,mask);
    assert(((missing & bit) != 0) == ((mask & bit) != 0 && (joined & bit) == 0));
    uint64_t before = nondet_uint64_t(), target = nondet_uint64_t();
    bool ok = nondet_bool(), panic = nondet_bool();
    uint64_t after = named_output_outcome(before,target,ok,panic);
    bool was = (before & bit) != 0, hit = (target & bit) != 0;
    assert(((after & bit) != 0) == (panic ? was && !hit : ok ? was || hit : was));
    return 0;
}
