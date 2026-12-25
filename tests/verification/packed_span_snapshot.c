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

enum { WIDTH = SNAPSHOT_WIDTH, CAPACITY = 2, OLD = 0, FRESH = 1 };
extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char blocks[2][sizeof(Allocation)+32];
static unsigned attempts, drops;
static bool reservation_fails;
static Reason diagnostic;
static Allocation *block(unsigned i) { return (Allocation *)(void *)blocks[i]; }

Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    assert(bytes > 0 && bytes <= CAPACITY*WIDTH && !(bytes % WIDTH));
    ++attempts;
    if (reservation_fails) return NULL;
    block(FRESH)->extent=(uint32_t)bytes;
    block(FRESH)->references=73;
    return block(FRESH);
}

void release_unique_packed(PackedList list) {
    assert(list.allocation==block(OLD) && list.allocation->references==41 && !drops);
    ++drops;
    // Poison the released payload to test self-snapshots as well as
    // snapshots of a caller's independent, still-live span.
    for (unsigned j=0;j<CAPACITY*WIDTH;++j) list.allocation->data[j]=255;
}

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    diagnostic=reason;
    assert(reason==P_INDEX || reason==E_MEMORY);
    return reason==P_INDEX?PANIC:ERROR;
}

static unsigned reference_bound(int64_t bound, unsigned length, bool relative) {
    int64_t position=relative?(int64_t)length+bound:bound;
    if (position<=0) return 0;
    if (position>=(int64_t)length) return length;
    return (unsigned)position;
}

int main(void) {
    unsigned length=nondet_unsigned()%(CAPACITY+1);
    bool self=(nondet_unsigned()&1)!=0;
    reservation_fails=(nondet_unsigned()&1)!=0;
    int64_t bounds[2]={(int)(nondet_unsigned()%7)-3,(int)(nondet_unsigned()%7)-3};
    unsigned flags=LIST|ITEM;
    if (nondet_unsigned()&1) flags|=RELATIVE;
    if (nondet_unsigned()&1) flags|=REL_END;
    if (nondet_unsigned()&1) flags|=OMIT_START;
    if (nondet_unsigned()&1) flags|=OMIT_END;
    unsigned char external[CAPACITY*WIDTH], initial[CAPACITY*WIDTH];
    for (unsigned j=0;j<CAPACITY*WIDTH;++j) {
        external[j]=(unsigned char)nondet_unsigned();
        block(OLD)->data[j]=(unsigned char)nondet_unsigned();
        initial[j]=self?block(OLD)->data[j]:external[j];
    }
    block(OLD)->references=41;
    block(OLD)->extent=CAPACITY*WIDTH;
    PackedList dst={block(OLD),self?length:CAPACITY};
    size_t old_length=dst.length;
    const unsigned char *source=self?block(OLD)->data:external;
    bool invalid=(bounds[0]<0 && !(flags&RELATIVE)) || (bounds[1]<0 && !(flags&REL_END));
    unsigned first=flags&OMIT_START?0:reference_bound(bounds[0],length,(flags&RELATIVE)!=0);
    unsigned last=flags&OMIT_END?length:reference_bound(bounds[1],length,(flags&REL_END)!=0);
    unsigned count=last>first?last-first:0;
    State state={0};
    int result=rt_snapshot_unique_span(&state,&dst,source,length,bounds,flags);
    assert(attempts==(unsigned)(!invalid && count!=0));
    assert(block(OLD)->references==41);
    if (invalid || (count && reservation_fails)) {
        assert(result==(invalid?PANIC:ERROR) && diagnostic==(invalid?P_INDEX:E_MEMORY));
        assert(dst.allocation==block(OLD) && dst.length==old_length && !drops);
        bool intact=true;
        for (unsigned j=0;j<CAPACITY*WIDTH;++j) intact &= source[j]==initial[j];
        assert(intact);
    } else {
        assert(result==OK && diagnostic==R_OK && drops==1 && dst.length==count);
        assert(dst.allocation==(count?block(FRESH):NULL));
        if (count) assert(dst.allocation->extent==count*WIDTH && dst.allocation->references==73);
        bool equal=true;
        for (unsigned j=0;j<count*WIDTH;++j)
            equal &= dst.allocation->data[j]==initial[first*WIDTH+j];
        assert(equal);
    }
    if (!self) {
        bool intact=true;
        for (unsigned j=0;j<CAPACITY*WIDTH;++j) intact &= external[j]==initial[j];
        assert(intact);
    }
}
