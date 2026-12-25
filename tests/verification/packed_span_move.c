#include "../../runtime/local_snapshot.c"
#include <assert.h>

#ifndef SNAPSHOT_WIDTH
#define SNAPSHOT_WIDTH 4
#endif
#if SNAPSHOT_WIDTH == 1
#define ITEM U8
#elif SNAPSHOT_WIDTH == 2
#define ITEM U16
#elif SNAPSHOT_WIDTH == 4
#define ITEM U32
#elif SNAPSHOT_WIDTH == 8
#define ITEM U64
#else
#error unsupported snapshot width
#endif

enum { WIDTH=SNAPSHOT_WIDTH, CAPACITY=2, SOURCE=0, DESTINATION=1 };
extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char blocks[2][sizeof(Allocation)+32];
static unsigned drops[2], attempts;
static Reason diagnostic;
static Allocation *block(unsigned i) {return (Allocation *)(void *)blocks[i];}

Allocation *acquire_unique(State *s,size_t bytes) {
    (void)s; (void)bytes;
    ++attempts;
    return NULL;
}

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    assert(list.allocation==block(SOURCE) || list.allocation==block(DESTINATION));
    unsigned i=list.allocation==block(SOURCE)?SOURCE:DESTINATION;
    assert(!drops[i]);
    ++drops[i];
    for (unsigned j=0;j<CAPACITY*WIDTH;++j) list.allocation->data[j]=255;
}

int rt_fail_code(State *s,Reason reason) {
    (void)s;
    diagnostic=reason;
    assert(reason==P_INDEX || reason==E_MEMORY);
    return reason==P_INDEX?PANIC:ERROR;
}

static unsigned reference_bound(int64_t bound,unsigned length,bool relative) {
    int64_t pos=relative?(int64_t)length+bound:bound;
    if (pos<=0) return 0;
    if (pos>=(int64_t)length) return length;
    return (unsigned)pos;
}

int main(void) {
    unsigned length=nondet_unsigned()%(CAPACITY+1);
    int64_t bounds[2]={(int)(nondet_unsigned()%7)-3,(int)(nondet_unsigned()%7)-3};
    unsigned flags=LIST|ITEM;
    if (nondet_unsigned()&1) flags|=RELATIVE;
    if (nondet_unsigned()&1) flags|=REL_END;
    if (nondet_unsigned()&1) flags|=OMIT_START;
    if (nondet_unsigned()&1) flags|=OMIT_END;
    unsigned char before[2][CAPACITY*WIDTH];
    for (unsigned i=0;i<2;++i) {
        block(i)->references=41+i;
        block(i)->extent=CAPACITY*WIDTH;
        for (unsigned j=0;j<CAPACITY*WIDTH;++j)
            before[i][j]=block(i)->data[j]=(unsigned char)nondet_unsigned();
    }
    PackedList src={block(SOURCE),length},dst={block(DESTINATION),CAPACITY};
    bool invalid=(bounds[0]<0 && !(flags&RELATIVE)) || (bounds[1]<0 && !(flags&REL_END));
    unsigned first=flags&OMIT_START?0:reference_bound(bounds[0],length,(flags&RELATIVE)!=0);
    unsigned last=flags&OMIT_END?length:reference_bound(bounds[1],length,(flags&REL_END)!=0);
    unsigned count=last>first?last-first:0;
    State state={0};
    int result=rt_take_unique_range(&state,&dst,&src,bounds,flags);
    assert(!attempts && block(SOURCE)->references==41 && block(DESTINATION)->references==42);
    if (invalid) {
        assert(result==PANIC && diagnostic==P_INDEX);
        assert(src.allocation==block(SOURCE) && src.length==length &&
               dst.allocation==block(DESTINATION) && dst.length==CAPACITY);
        assert(!drops[SOURCE] && !drops[DESTINATION]);
        bool intact=true;
        for (unsigned i=0;i<2;++i)
            for (unsigned j=0;j<CAPACITY*WIDTH;++j) intact &= block(i)->data[j]==before[i][j];
        assert(intact);
    } else {
        assert(result==OK && diagnostic==R_OK && !src.allocation && !src.length);
        assert(dst.length==count && dst.allocation==(count?block(SOURCE):NULL));
        assert(drops[DESTINATION]==1 && drops[SOURCE]==(unsigned)(!count));
        bool equal=true;
        for (unsigned j=0;j<count*WIDTH;++j)
            equal &= dst.allocation->data[j]==before[SOURCE][first*WIDTH+j];
        assert(equal);
    }
}
