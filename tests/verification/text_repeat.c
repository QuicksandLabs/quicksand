#include "text_repeat_layout.h"
#include <assert.h>

extern size_t nondet_size_t(void);
extern uint64_t nondet_uint64_t(void);

int main(void) {
    size_t units = nondet_size_t(), length = nondet_size_t(), old = length;
    uint64_t times = nondet_uint64_t();
    bool ok = checked_repeated_length(units, times, &length);
    if (units > MAX_LENGTH || (units && times > MAX_LENGTH)) assert(!ok);
    else if (!units) assert(ok && length == 0);
    else {
        uint64_t expected = (uint64_t)units * times;
        assert(ok == (expected <= MAX_LENGTH));
        if (ok) assert(length == expected && length <= MAX_LENGTH);
    }
    if (!ok) assert(length == old);
    size_t total = nondet_size_t(), filled = nondet_size_t();
    if (total <= MAX_LENGTH && filled && filled < total) {
        size_t n = repeat_copy_amount(filled, total);
        assert(n && n <= filled && filled + n <= total);
        assert((filled + n) * 2 <= (size_t)MAX_LENGTH * 2);
    }
    return 0;
}
