#include "rest_pack_layout.h"
#include <assert.h>

extern unsigned nondet_uint(void);
extern _Bool nondet_bool(void);

int main(void) {
    // Model an arbitrary accepted instruction interval and arbitrary
    // branch/fallthrough path of ten edges. The pack formation and
    // result call are distinct instructions; result reads occur only
    // later in the interval. Scratch is valid for the current generation
    // only. A branch exiting the interval kills the modeled loan.
    unsigned producer = 1 + nondet_uint() % 3;
    unsigned call = producer + 1 + nondet_uint() % 2;
    unsigned last = call + 1 + nondet_uint() % 2;
    unsigned pc = 0;
    bool fresh = false, returned = false;
    for (unsigned step = 0; step < 10; ++step) {
        if (pc == producer) { fresh = true; returned = false; }
        if (pc == call) { assert(fresh); returned = true; }
        if (pc > call && pc <= last) assert(fresh && returned);
        unsigned next = pc + 1;
        if (nondet_bool()) {
            next = nondet_uint() % 10;
            if (!rest_result_edge_safe(producer, last, pc, next)) return 0;
            assert(next <= producer || next > last);
        }
        if (next < producer || next > last) fresh = returned = false;
        pc = next;
    }
    return 0;
}
