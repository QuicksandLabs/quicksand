#include "../../runtime/pages.h"
#include <assert.h>
#include "../../runtime/unique_packed.c"

extern unsigned nondet_unsigned(void);
static Allocation *objects[2];
static unsigned released[2];

void reclaim_local(Allocation *owner) {
    unsigned j=owner==objects[1];
    assert(owner==objects[j] && !released[j]);
    ++released[j];
}

/* Scope: the native two-word piece argument only points to backing text.
 * Destroying the independent piece array may precede the read, but the
 * backing owner must still live. Both normal and failed calls clean up
 * unique owners once. The compiler separately proves the view's origin
 * and liveness interval across the actual call graph. */
int main(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation)+32]={{0}};
    for (unsigned j=0;j<2;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=31+j;
    }
    unsigned char *source=objects[0]->data;
    unsigned char *data=source+TEXT_PREFIX;
    data[0]='a';data[1]='b';data[2]='c';
    PackedList list={0}, moved={0};
    bool split_failed=(nondet_unsigned()&1)!=0;
    bool index_failed=(nondet_unsigned()&1)!=0;
    bool call_failed=(nondet_unsigned()&1)!=0;
    if (!split_failed) {
        list=(PackedList){objects[1],1};
        TextBytes item={.address=(uintptr_t)(data+1),.length=2};
        TextBytes *cell=(TextBytes *)(void *)objects[1]->data;
        *cell=item;
        rt_move_unique_packed(&moved,&list);
        if (!index_failed) {
            TextBytes argument=*(TextBytes *)(void *)moved.allocation->data;
            rt_drop_unique_packed(&moved);
            assert(released[1]==1 && !released[0]);
            if (!call_failed) {
                const unsigned char *span=(const unsigned char *)argument.address;
                assert(argument.length==2 && span[0]=='b' && span[1]=='c');
            }
        }
    }
    rt_drop_unique_packed(&list);
    rt_drop_unique_packed(&moved);
    rt_drop_unique_whole_text(&source);
    assert(released[0]==1 && released[1]==!split_failed);
    assert(objects[0]->references==31 && objects[1]->references==32);
}
