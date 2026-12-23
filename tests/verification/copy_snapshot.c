#include "copy_snapshot.h"
#include <assert.h>

extern int nondet_int(void);
extern bool nondet_bool(void);
extern uint32_t nondet_uint32(void);

int main(void) {
    int index = nondet_int(), last = nondet_int(), omitted = nondet_int();
    bool plain = nondet_bool();
    uint32_t shape = nondet_uint32();
    __ESBMC_assume(index >= 0 && index < 64 && last >= -1 && last < 64);
    __ESBMC_assume(omitted >= 0 && omitted < 64);
    bool snapshot = copy_argument_snapshot(plain, shape, index, last);
    assert(snapshot == (!plain || shape != 0 || index < last));
    if (!snapshot) assert(plain && !shape && index >= last);
    if (!snapshot && omitted <= last) assert(omitted <= index);
    if (omitted > index && omitted <= last) assert(snapshot);
    if (last == -1 && plain && !shape) assert(!snapshot);
}
