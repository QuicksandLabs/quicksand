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

/* A direct read may finish before a dependent view. Keep the same
 * owner through both observations, and destroy it once even when
 * computing the subview or earlier output fails. */
static void delayed_view_observation(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation) + 16] = {{0}};
    for (unsigned j=0;j<2;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=11+j;
        reclaimed[j]=0;
    }
    unsigned char *source=objects[0]->data;
    unsigned char *base=source+TEXT_PREFIX;
    for (unsigned j=0;j<3;++j) base[j]=(unsigned char)('a'+j);
    bool view_failed=(nondet_unsigned()&1)!=0;
    bool first_failed=(nondet_unsigned()&1)!=0;
    assert(source==objects[0]->data && !reclaimed[0]);
    if (!view_failed && !first_failed) {
        const unsigned char *view=base+1;
        assert(view[0]=='b' && view[1]=='c' && !reclaimed[0]);
    }
    rt_drop_unique_whole_text(&source);
    assert(reclaimed[0]==1 && !source && objects[0]->references==11);
}

/* Ownership handoff precedes a self-extension that may fail. A native
 * move leaves exactly one location for automatic cleanup in either
 * outcome, without consulting the allocation's reference field. */
static void self_grow_owner(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation) + 16] = {{0}};
    for (unsigned j=0;j<2;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=17+j;
        reclaimed[j]=0;
    }
    unsigned char *source=objects[0]->data,*alias=NULL;
    bool grow_alias=(nondet_unsigned()&1)!=0;
    bool grow_fails=(nondet_unsigned()&1)!=0;
    if (grow_alias) rt_move_unique_whole_text(&alias,&source);
    unsigned char **owner=grow_alias?&alias:&source;
    assert(*owner==objects[0]->data && !reclaimed[0] && !(grow_alias?source:alias));
    if (!grow_fails) {
        // Model successful relocated allocation; the C runtime tests
        // separately exercise actual native self-extension and remap.
        unsigned char *fresh=objects[1]->data;
        rt_move_unique_whole_text(owner,&fresh);
        assert(*owner==objects[1]->data && reclaimed[0]==1 && !fresh);
    }
    rt_drop_unique_whole_text(&source);
    rt_drop_unique_whole_text(&alias);
    assert(reclaimed[0]==1 && reclaimed[1]==!grow_fails);
    assert(objects[0]->references==17 && objects[1]->references==18);
}

/* The caller acquires the callee's header once. The independent
 * clone may fail before publication; a subsequent growth may fail after
 * publication. A scalar read-only call uses a borrowed copy of the
 * header word, never a second owner. Exercise actual native moves and
 * destruction; allocation success is abstracted and the concrete
 * machine-register save/restore is covered by generated pin tests. */
static void returned_owner_and_clone(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation) + 16] = {{0}};
    for (unsigned j=0;j<2;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=31+j;
        reclaimed[j]=0;
    }
    bool returned=(nondet_unsigned()&1)!=0;
    bool cloned=returned && (nondet_unsigned()&1)!=0;
    bool grew=cloned && (nondet_unsigned()&1)!=0;
    unsigned char *callee=objects[0]->data,*caller=NULL,*copy=NULL;
    if (returned) rt_move_unique_whole_text(&caller,&callee);
    rt_drop_unique_whole_text(&callee);
    assert(!callee && reclaimed[0]==!returned);
    if (cloned) {
        unsigned char *fresh=objects[1]->data;
        rt_move_unique_whole_text(&copy,&fresh);
        assert(!fresh && caller!=copy);
    }
    if (grew) {
        const unsigned char *borrow=caller;
        assert(borrow==objects[0]->data && copy==objects[1]->data);
        assert(!reclaimed[0] && !reclaimed[1]);
    }
    rt_drop_unique_whole_text(&caller);
    rt_drop_unique_whole_text(&copy);
    assert(!caller && !copy && reclaimed[0]==1 && reclaimed[1]==cloned);
    assert(objects[0]->references==31 && objects[1]->references==32);
}

int main(void) {
    deferred_rebind(); repeated_join_loan(); delayed_view_observation(); self_grow_owner(); returned_owner_and_clone(); return 0;
}
