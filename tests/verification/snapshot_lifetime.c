#include "snapshot_lifetime.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

enum { EVENTS = 6 };
int main(void) {
    int formed = (int)(nondet_unsigned() % EVENTS), last = formed;
    bool source_write[EVENTS], source_drop[EVENTS], slice_write[EVENTS], pointer_write[EVENTS], read[EVENTS];
    for (int j = 0; j < EVENTS; ++j) {
        source_write[j] = nondet_unsigned() % 2 != 0;
        source_drop[j] = nondet_unsigned() % 2 != 0;
        slice_write[j] = nondet_unsigned() % 2 != 0;
        pointer_write[j] = nondet_unsigned() % 2 != 0;
        read[j] = j > formed && nondet_unsigned() % 2 != 0;
        if (read[j]) last = j;
    }
    bool copy = false;
    for (int j = 0; j < EVENTS; ++j)
        copy |= snapshot_lifetime_conflict(formed, last, j,
                 source_write[j] || source_drop[j] || slice_write[j] || pointer_write[j]);
    for (int j = 0; j < EVENTS; ++j) {
        if (j > formed && j <= last && (source_write[j] || source_drop[j] || slice_write[j] || pointer_write[j]))
            assert(copy);
        if (read[j] && !copy)
            for (int k = formed+1; k <= j; ++k)
                assert(!source_write[k] && !source_drop[k] && !slice_write[k] && !pointer_write[k]);
    }
    if (!copy)
        assert(formed <= last);
    return 0;
}
