#include <assert.h>
#include <stdbool.h>
#include "text_header_transfer.h"
#include "types.h"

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

/* A sibling component has a fixed raw-word extent followed by an
 * array of typed owner cells. This abstract handoff uses the production
 * word/stack size formula and header move; direct runtime tests exercise
 * the actual exchange allocator and destructor. */
static void tail_exchange(void) {
    unsigned slots = nondet_unsigned() % 8 + 1;
    unsigned count = nondet_unsigned() % 2 + 1;
    unsigned raw = slots - 1;
    assert(typed_argument_offset(raw) <= typed_argument_bytes(raw + count));
    assert(typed_argument_offset(raw + count) <= typed_argument_bytes(raw + count));
    assert(native_owned_text_tail_bytes(slots, count) ==
           typed_argument_bytes(raw + count) + 2 * FRAME_RESERVE + 16);
    unsigned char identities[2] = {11, 23};
    unsigned released[2] = {0};
    unsigned char *source[2] = {identities, identities + 1};
    unsigned char *exchange[2] = {0}, *target[2] = {0}, *outcome[2] = {0};
    bool entered = (nondet_unsigned() & 1) != 0;
    bool failed = (nondet_unsigned() & 1) != 0;
    for (unsigned j = 0; j < 2; ++j) {
        exchange[j] = take_text_header(source + j);
        assert(!source[j]);
    }
    if (entered) {
        for (unsigned j = 0; j < 2; ++j) {
            target[j] = take_text_header(exchange + j);
            assert(!exchange[j] && target[j] == identities + j);
            if (failed) outcome[j] = take_text_header(target + j);
            drop_model(target + j, identities + j, released + j);
        }
    }
    for (unsigned j = 0; j < 2; ++j) {
        drop_model(source + j, identities + j, released + j);
        drop_model(exchange + j, identities + j, released + j);
        drop_model(outcome + j, identities + j, released + j);
        assert(released[j] == 1);
    }
}

/* The mixed packet has raw borrowed headers plus actual owner cells.
 * Model two sibling generations, including failed frame entry and failure
 * before a fresh header is available. Direct C tests run the real wrapper
 * and runtime destructors; this checks the bounded handoff protocol. */
static void collection_tail_exchange(void) {
    unsigned slots = nondet_unsigned() % 8 + 1;
    unsigned text_count = nondet_unsigned() % 3 + 1;
    unsigned list_count = nondet_unsigned() % 3 + 1;
    unsigned raw = slots - 1, owners = text_count + 2 * list_count;
    size_t text_end = typed_argument_offset(raw + text_count);
    size_t list_end = typed_argument_offset(raw + owners);
    assert(typed_argument_offset(raw) < text_end && text_end < list_end);
    assert(list_end <= typed_argument_bytes(raw + owners));
    assert(native_owned_text_tail_bytes(slots, owners) ==
           typed_argument_bytes(raw + owners) + 2 * FRAME_RESERVE + 16);
    unsigned char ids[4] = {1, 2, 3, 4}; /* literal, two fresh headers, list identity */
    unsigned released[4] = {0};
    unsigned char *borrow = ids, *text_owner = NULL, *list_owner = ids + 3;
    unsigned char *frame_list = NULL, *fresh = NULL, *result_list = NULL;
    unsigned generations = 0;
    for (unsigned j = 0; j < 2; ++j) {
        if (nondet_unsigned() & 1) break; /* failed frame entry */
        frame_list = take_text_header(&list_owner);
        assert(frame_list == ids + 3 && !list_owner);
        assert(borrow == ids + j && !released[j]);
        if (nondet_unsigned() & 1) { /* final result, including typed failure */
            result_list = take_text_header(&frame_list);
            break;
        }
        if (nondet_unsigned() & 1) { /* failed fresh allocation */
            drop_model(&frame_list, ids + 3, released + 3);
            break;
        }
        fresh = ids + j + 1;
        borrow = fresh;
        list_owner = take_text_header(&frame_list);
        if (text_owner) drop_model(&text_owner, ids + j, released + j);
        text_owner = take_text_header(&fresh);
        ++generations;
        assert(text_owner == borrow && !released[j + 1]);
    }
    if (text_owner) drop_model(&text_owner, ids + generations, released + generations);
    drop_model(&frame_list, ids + 3, released + 3);
    drop_model(&list_owner, ids + 3, released + 3);
    drop_model(&result_list, ids + 3, released + 3);
    assert(!released[0] && released[3] == 1);
    for (unsigned j = 1; j <= 2; ++j) assert(released[j] == (j <= generations));
    assert(!fresh && !text_owner && !frame_list && !list_owner && !result_list);
}

/* A closed caller loan uses the same raw header pointer for the
 * parameter and the non-owning outcome. The descriptor's destruction
 * layout is fixed at the constructor. Neither a successful call nor
 * a caught/discarded borrowed result consumes the caller's owner.
 * This bounded model checks transfer/destruction, not the compiler's
 * separate CFG proof or final instruction encoding. */
static void caught_argument_loan(void) {
    unsigned char identity[2] = {31, 47};
    unsigned released[2] = {0};
    unsigned char *caller = identity, *local = NULL, *payload = NULL, *caught = NULL;
    bool entered = (nondet_unsigned() & 1) != 0;
    bool failed = (nondet_unsigned() & 1) != 0;
    bool private_result = (nondet_unsigned() & 1) != 0;
    bool read = (nondet_unsigned() & 1) != 0;
    if (entered && failed) {
        if (private_result) {
            local = identity + 1;
            payload = take_text_header(&local);
            assert(!local && payload == identity + 1);
            if (read) {
                caught = take_text_header(&payload);
                assert(caught == identity + 1 && !released[1]);
                drop_model(&caught, identity + 1, released + 1);
            }
            drop_model(&payload, identity + 1, released + 1);
            assert(released[1] == 1);
        } else {
            payload = caller;
            if (read) {
                caught = payload;
                assert(caught == caller && *caught == 31 && !released[0]);
            }
            // The borrowed alternative has no destruction duty.
            payload = caught = NULL;
            assert(!released[1]);
        }
    }
    assert(caller == identity && *caller == 31 && !released[0]);
    drop_model(&caller, identity, released);
    assert(released[0] == 1 && !caller && !local && !payload && !caught);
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
    tail_exchange();
    collection_tail_exchange();
    caught_argument_loan();
    return 0;
}
