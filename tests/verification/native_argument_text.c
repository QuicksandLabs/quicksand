#include "../../runtime/pages.h"
#include <assert.h>
#include "text_header_transfer.h"
#include "../../runtime/unique_packed.c"

extern unsigned nondet_unsigned(void);

static Allocation *objects[3];
static unsigned reclaimed[3];

void reclaim_local(Allocation *owner) {
    unsigned id = 0;
    while (id < 3 && objects[id] != owner) ++id;
    assert(id < 3);
    assert(!reclaimed[id]);
    ++reclaimed[id];
}

/* Bounded model of the emitted parameter-entry transfer (not a proof of
 * the x86 instruction encoding). The call packet holds an owner address,
 * so failed frame entry cannot consume the caller's independent value. */
static void argument_text_transfer(void) {
    _Alignas(Allocation) unsigned char storage[3][sizeof(Allocation) + 16] = {{0}};
    const unsigned refs[3] = {7,19,42};
    for (unsigned j = 0; j < 3; ++j) {
        objects[j] = (Allocation *)(void *)storage[j];
        objects[j]->references = refs[j];
        reclaimed[j] = 0;
    }
    unsigned char *caller[3] = {objects[0]->data, objects[1]->data, objects[2]->data};
    unsigned char *callee[2] = {0}, *outcome[2] = {0};
    unsigned char **packet[2] = {caller+1, caller+2};
    bool entered = (nondet_unsigned() & 1) != 0;
    bool failed = (nondet_unsigned() & 1) != 0;
    if (entered) {
        for (unsigned j = 0; j < 2; ++j) callee[j] = take_text_header(packet[j]);
        assert(!caller[1] && !caller[2]);
        if (failed)
            for (unsigned j = 0; j < 2; ++j) outcome[j] = take_text_header(callee+j);
        rt_release_unique_whole_frame(callee, 2);
    } else {
        assert(caller[1] == objects[1]->data && caller[2] == objects[2]->data);
        assert(!callee[0] && !callee[1]);
    }
    assert(caller[0] == objects[0]->data && reclaimed[0] == 0);
    rt_release_unique_whole_frame(caller, 3);
    if (entered && failed) {
        assert(outcome[0] == objects[1]->data && outcome[1] == objects[2]->data);
        assert(reclaimed[1] == 0 && reclaimed[2] == 0);
    }
    rt_release_unique_whole_frame(outcome, 2);
    for (unsigned j = 0; j < 3; ++j) {
        assert(reclaimed[j] == 1);
        assert(objects[j]->references == refs[j]);
    }
}

int main(void) {
    argument_text_transfer();
    return 0;
}
