#include <assert.h>
#include <stdbool.h>
#include "text_header_transfer.h"

extern unsigned nondet_unsigned(void);

/* Abstract cleanup model: the unique-frame destructor is separately
 * checked against the runtime by unique_text_ownership.c. This isolates
 * the ownership protocol of the emitted parameter-entry move, not its
 * instruction encoding or allocator implementation. */
static void drop_model(unsigned char **owner, unsigned char *identity,
                       unsigned *released) {
    if (!*owner) return;
    assert(*owner == identity);
    assert(*released == 0);
    ++*released;
    *owner = NULL;
}

int main(void) {
    unsigned char objects[3] = {7,19,42};
    unsigned released[3] = {0};
    unsigned char *caller[3] = {objects, objects+1, objects+2};
    unsigned char *callee[2] = {0}, *outcome[2] = {0};
    unsigned char **packet[2] = {caller+1, caller+2};
    bool entered = (nondet_unsigned() & 1) != 0;
    bool failed = (nondet_unsigned() & 1) != 0;
    if (entered) {
        for (unsigned j = 0; j < 2; ++j) callee[j] = take_text_header(packet[j]);
        assert(!caller[1] && !caller[2]);
        if (failed)
            for (unsigned j = 0; j < 2; ++j) outcome[j] = take_text_header(callee+j);
        for (unsigned j = 0; j < 2; ++j) drop_model(callee+j, objects+j+1, released+j+1);
    } else {
        assert(caller[1] == objects+1 && caller[2] == objects+2);
        assert(!callee[0] && !callee[1]);
    }
    assert(caller[0] == objects && released[0] == 0);
    for (unsigned j = 0; j < 3; ++j) drop_model(caller+j, objects+j, released+j);
    if (entered && failed) {
        assert(outcome[0] == objects+1 && outcome[1] == objects+2);
        assert(released[1] == 0 && released[2] == 0);
    }
    for (unsigned j = 0; j < 2; ++j) drop_model(outcome+j, objects+j+1, released+j+1);
    for (unsigned j = 0; j < 3; ++j) assert(released[j] == 1);
    assert(objects[0] == 7 && objects[1] == 19 && objects[2] == 42);
    return 0;
}
