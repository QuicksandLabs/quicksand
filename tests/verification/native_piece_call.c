#include "../../runtime/pages.h"
#include <assert.h>
#include "../../runtime/unique_packed.c"

extern unsigned nondet_unsigned(void);
static Allocation *objects[4];
static unsigned released[4];

void reclaim_local(Allocation *owner) {
    unsigned j=0;
    while (j<4 && owner!=objects[j]) ++j;
    assert(j<4 && !released[j]);
    ++released[j];
}

/* Scope: the native two-word piece argument only points to backing text.
 * Destroying the independent piece array may precede the read, but the
 * backing owner must still live. Both normal and failed calls clean up
 * unique owners once. The compiler separately proves the view's origin
 * and liveness interval across the actual call graph. */
static void single_source(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation)+32]={{0}};
    for (unsigned j=0;j<2;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=31+j;
        released[j]=0;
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

/* Either caller argument may supply a returned piece. The cell and
 * borrowed call carry just its actual pointer and count. Both possible
 * owners remain valid through the call; neither needs a selector or a
 * reference-count operation. */
static void two_sources(void) {
    _Alignas(Allocation) unsigned char storage[3][sizeof(Allocation)+32]={{0}};
    for (unsigned j=0;j<3;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=41+j;
        released[j]=0;
    }
    unsigned char *first=objects[0]->data,*second=objects[1]->data;
    first[TEXT_PREFIX]='a';second[TEXT_PREFIX]='b';
    bool choose_second=(nondet_unsigned()&1)!=0;
    bool fail=(nondet_unsigned()&1)!=0;
    PackedList list={objects[2],1};
    TextBytes *cell=(TextBytes *)(void *)objects[2]->data;
    *cell=(TextBytes){(uintptr_t)((choose_second?second:first)+TEXT_PREFIX),1};
    TextBytes span=*cell;
    rt_drop_unique_packed(&list);
    assert(released[2]==1 && !released[0] && !released[1]);
    if (!fail) assert(span.length==1 && *(const unsigned char *)span.address==(choose_second?'b':'a'));
    rt_drop_unique_whole_text(&first);
    rt_drop_unique_whole_text(&second);
    for (unsigned j=0;j<3;++j) assert(released[j]==1 && objects[j]->references==41+j);
}

/* Rebinding a dead piece-array home to a freshly produced array does
 * not invalidate an already extracted pointer to the first backing
 * string. The arrays are independent; the two backing owners remain
 * live until the last reads, on either success or a propagated failure. */
static void independent_rebind(void) {
    _Alignas(Allocation) unsigned char storage[4][sizeof(Allocation)+32]={{0}};
    for (unsigned j=0;j<4;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=51+j;
        released[j]=0;
    }
    unsigned char *a=objects[0]->data,*b=objects[1]->data;
    a[TEXT_PREFIX]='a';b[TEXT_PREFIX]='b';
    PackedList first={objects[2],1}, second={0};
    TextBytes *cell=(TextBytes *)(void *)objects[2]->data;
    *cell=(TextBytes){(uintptr_t)(a+TEXT_PREFIX),1};
    TextBytes old=*cell;
    rt_drop_unique_packed(&first);
    bool allocation_failed=(nondet_unsigned()&1)!=0;
    if (!allocation_failed) {
        second=(PackedList){objects[3],1};
        TextBytes *next=(TextBytes *)(void *)objects[3]->data;
        *next=(TextBytes){(uintptr_t)(b+TEXT_PREFIX),1};
        TextBytes current=*next;
        rt_drop_unique_packed(&second);
        assert(released[2]==1 && released[3]==1 && !released[0] && !released[1]);
        assert(old.length==1 && current.length==1 && *(const unsigned char *)old.address=='a' &&
               *(const unsigned char *)current.address=='b');
    }
    rt_drop_unique_packed(&second);
    rt_drop_unique_whole_text(&a);
    rt_drop_unique_whole_text(&b);
    assert(released[0]==1 && released[1]==1 && released[2]==1 && released[3]==!allocation_failed);
    for (unsigned j=0;j<4;++j) assert(objects[j]->references==51+j);
}

/* A source-level branch chooses literal or fresh text. The native
 * continuations have the same pointer/count observations, but only the
 * owned lane has an owner to destroy. The piece array is a separate
 * native allocation, regardless of which lane created it. */
static void static_or_owned_lane(void) {
    _Alignas(Allocation) unsigned char storage[2][sizeof(Allocation)+32]={{0}};
    for (unsigned j=0;j<2;++j) {
        objects[j]=(Allocation *)(void *)storage[j];
        objects[j]->references=61+j;
        released[j]=0;
    }
    static const unsigned char literal[]="ab";
    unsigned char *owner=NULL;
    bool dynamic=(nondet_unsigned()&1)!=0;
    bool failed=(nondet_unsigned()&1)!=0;
    const unsigned char *view;
    if (dynamic) {
        owner=objects[0]->data;
        owner[TEXT_PREFIX]='c';owner[TEXT_PREFIX+1]='d';
        view=owner+TEXT_PREFIX+1;
    } else view=literal+1;
    PackedList pieces={objects[1],1};
    TextBytes *cell=(TextBytes *)(void *)objects[1]->data;
    *cell=(TextBytes){(uintptr_t)view,1};
    TextBytes span=*cell;
    rt_drop_unique_packed(&pieces);
    assert(!released[0] && released[1]==1);
    if (!failed) assert(span.length==1 && *(const unsigned char *)span.address==(dynamic?'d':'b'));
    if (dynamic) rt_drop_unique_whole_text(&owner);
    assert(!owner && released[0]==dynamic && released[1]==1);
    assert(objects[0]->references==61 && objects[1]->references==62);
}

int main(void) {single_source();two_sources();independent_rebind();static_or_owned_lane();return 0;}
