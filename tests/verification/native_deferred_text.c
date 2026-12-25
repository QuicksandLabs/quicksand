#include "../../runtime/pages.h"
#include <assert.h>
#include "../../runtime/unique_packed.c"

extern unsigned nondet_unsigned(void);
static Allocation *objects[2];
static unsigned reclaimed[2];

void reclaim_local(Allocation *owner) {
    unsigned j = owner == objects[1];
    assert(owner == objects[j] && !reclaimed[j]);
    ++reclaimed[j];
}

/* Model the statically closed pending interval. Reads use the one
 * live owner; allocation of a replacement precedes the infallible
 * rebind. Either name may receive the new header. Verify the actual
 * native moves/destructors and preserve the old generation on failure.
 * The compiler's separate control-flow recognition is not modeled. */
static void deferred_rebind(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation) + 16] = {{0}};
    for (unsigned j = 0; j < 2; ++j) {
        objects[j] = (Allocation *)(void *)storage[j];
        objects[j]->references = 7 + j;
    }
    unsigned char *source = objects[0]->data, *alias = NULL, *fresh = NULL;
    bool failed = (nondet_unsigned() & 1) != 0;
    bool replace_source = (nondet_unsigned() & 1) != 0;
    bool earlier_read = (nondet_unsigned() & 1) != 0;
    if (earlier_read) assert(source == objects[0]->data && !reclaimed[0] && !alias);
    if (!failed) {
        fresh = objects[1]->data;
        if (replace_source) {
            rt_move_unique_whole_text(&alias, &source);
            assert(!source && alias == objects[0]->data);
            rt_move_unique_whole_text(&source, &fresh);
        } else rt_move_unique_whole_text(&alias, &fresh);
        assert(!fresh && source != alias && !reclaimed[0] && !reclaimed[1]);
        assert(source == objects[replace_source]->data);
        assert(alias == objects[!replace_source]->data);
    } else {
        assert(source == objects[0]->data && !alias && !fresh);
        assert(!reclaimed[0] && !reclaimed[1]);
    }
    rt_drop_unique_whole_text(&source);
    rt_drop_unique_whole_text(&alias);
    rt_drop_unique_whole_text(&fresh);
    assert(reclaimed[0] == 1 && reclaimed[1] == !failed);
    assert(objects[0]->references == 7 && objects[1]->references == 8);
}

/* Repeated join parts are two borrowed header words, not two owning
 * cells. Both observations precede the one source destruction; a failed
 * join still leaves that one source for cleanup. */
static void repeated_join_loan(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation) + 16] = {{0}};
    for (unsigned j = 0; j < 2; ++j) {
        objects[j] = (Allocation *)(void *)storage[j];
        objects[j]->references = 7 + j;
        reclaimed[j] = 0;
    }
    unsigned char *source = objects[0]->data, *result = NULL;
    const unsigned char *parts[2] = {source, source};
    bool success = (nondet_unsigned() & 1) != 0;
    assert(parts[0] == source && parts[1] == source && !reclaimed[0]);
    if (success) result = objects[1]->data;
    rt_drop_unique_whole_text(&source);
    assert(reclaimed[0] == 1 && !source);
    if (result) assert(!reclaimed[1] && result == objects[1]->data);
    rt_drop_unique_whole_text(&result);
    assert(reclaimed[1] == success && objects[0]->references == 7 && objects[1]->references == 8);
}

int main(void) { deferred_rebind(); repeated_join_loan(); return 0; }
