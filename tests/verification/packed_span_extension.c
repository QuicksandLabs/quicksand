#include "../../runtime/runtime.h"
#include "../../runtime/packed_list.c"
#include <assert.h>

#ifndef EXTEND_FAILURE
#define EXTEND_FAILURE 0
#endif

extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char memory[2][sizeof(Allocation)+16];
static unsigned allocations, drops;
static Allocation *block(unsigned i) { return (Allocation *)(void *)memory[i]; }

/* Abstract the allocator's successful reservation or failure, while
 * exercising the actual production reserve and span-extension routines. */
size_t block_bytes(size_t bytes) { return bytes + sizeof(Allocation); }
Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    assert(bytes <= 16 && bytes >= 4);
    ++allocations;
    if (EXTEND_FAILURE) return NULL;
    block(1)->extent = (uint32_t)bytes;
    block(1)->references = 73;
    return block(1);
}
Allocation *grow_unique_direct(State *s, Allocation *p, size_t bytes) {
    (void)s; (void)p; (void)bytes;
    assert(false); // bounded old block is not in the direct-map class
    return NULL;
}
void release_unique_packed(PackedList list) {
    assert(list.allocation == block(0) && list.allocation->references == 41);
    ++drops;
}
int rt_fail_code(State *s, Reason problem) {
    (void)s; assert(problem == E_MEMORY); return ERROR;
}

int main(void) {
    unsigned length=1+(nondet_unsigned()&1);
    unsigned count=nondet_unsigned()%3;
    bool reserve=(nondet_unsigned()&1)!=0;
    unsigned capacity=reserve?4:length;
    block(0)->extent=capacity*4;
    block(0)->references=41;
    PackedList home={block(0),length};
    uint32_t old[2]={nondet_unsigned(),nondet_unsigned()};
    uint32_t source[2]={nondet_unsigned(),nondet_unsigned()};
    const uint32_t first=source[0], second=source[1];
    for(unsigned j=0;j<length;++j) store_scalar_cell(block(0)->data+j*4,old[j],I32);
    State s={0}; s.limit=64;
    int result=rt_extend_unique_packed_span(&s,&home,(const unsigned char *)source,count,LIST|I32);
    bool grows=length+count>capacity;
    assert(allocations==(unsigned)grows);
    assert(source[0]==first && source[1]==second && block(0)->references==41);
    if (grows && EXTEND_FAILURE) {
        assert(result==ERROR && home.allocation==block(0) && home.length==length && !drops);
        for(unsigned j=0;j<length;++j) assert((uint32_t)scalar_cell_bits(home.allocation->data+j*4,I32)==old[j]);
    } else {
        assert(result==OK && home.length==length+count && drops==(unsigned)grows);
        assert(home.allocation==block(grows?1:0));
        for(unsigned j=0;j<length;++j) assert((uint32_t)scalar_cell_bits(home.allocation->data+j*4,I32)==old[j]);
        for(unsigned j=0;j<count;++j) assert((uint32_t)scalar_cell_bits(home.allocation->data+(length+j)*4,I32)==source[j]);
    }
}
