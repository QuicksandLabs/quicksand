#include "slice_layout.h"
#include <assert.h>

extern int64_t nondet_int64_t(void);
extern int32_t nondet_int32_t(void);
extern uint32_t nondet_uint32_t(void);
#ifndef SLICE_STRIDE
#define SLICE_STRIDE -8
#endif

int main(void) {
    const int32_t source = SLICE_STRIDE;
    const int64_t step = nondet_int64_t();
    const uint32_t count = nondet_uint32_t();
    const int32_t initial = nondet_int32_t();
    int32_t result = initial;
    bool accepted = checked_dynamic_stride(source, step, count, &result);
    bool valid = source != 0 && source >= -(int32_t)MAX_HEAP && source <= MAX_HEAP;
    if (!valid) {
        assert(!accepted && result == initial);
    } else if (count <= 1) {
        assert(accepted && result == source);
    } else if (step == 0 || step < -(int64_t)MAX_LENGTH || step > MAX_LENGTH) {
        assert(!accepted && result == initial);
    } else {
        int64_t product = (int64_t)source * step;
        bool fits = product >= -(int64_t)MAX_HEAP && product <= MAX_HEAP;
        assert(accepted == fits);
        if (accepted) {
            assert(result == product && result != 0);
        } else assert(result == initial);
    }
    return 0;
}
