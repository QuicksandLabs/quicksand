#include "text_origin.h"
#include <assert.h>

extern bool nondet_bool(void);

int main(void) {
    // All admitted static argument bits must be literal at every caller,
    // regardless of edge order. One unsupported edge or no callers
    // rejects every parameter claim.
    uint64_t candidate=0, literals[3]={0};
    bool direct[3]={0};
    unsigned count=0;
    for (unsigned j=0;j<3;++j) if (nondet_bool()) ++count;
    for (int j=0;j<3;++j) {
        if (nondet_bool()) candidate |= UINT64_C(1) << j;
        direct[j]=nondet_bool();
        for (int k=0;k<3;++k) if (nondet_bool()) literals[j] |= UINT64_C(1) << k;
    }
    uint64_t accepted=candidate;
    for (unsigned j=0;j<count;++j) accepted=static_argument_intersection(accepted,literals[j],direct[j]);
    accepted=static_argument_finish(accepted,count != 0);
    for (unsigned k=0;k<3;++k) {
        uint64_t bit=UINT64_C(1) << k;
        bool expected=count != 0 && (candidate & bit);
        for (unsigned j=0;j<count;++j) expected &= direct[j] && (literals[j] & bit);
        assert(!!(accepted & bit)==expected);
    }
    return 0;
}
