#include "row_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
#ifndef HEADER_ROW_BLOCK
#define HEADER_ROW_BLOCK 1
#endif
    unsigned block=HEADER_ROW_BLOCK;
    unsigned span=block ? block : 1;
    _Alignas(RowLayout) unsigned char data[sizeof(RowLayout)+3*sizeof(RowColumn)+3*sizeof(RowLeaf)]={0};
    RowLayout *layout=(RowLayout *)(void *)data;
    *layout=(RowLayout){.block=block,.pitch=72*span,.count=3,.slots=3,.quantum=8,.managed=2};
    layout->columns[0]=(RowColumn){0,4,0,1,4};
    layout->columns[1]=(RowColumn){8*span,32,1,1,8};
    layout->columns[2]=(RowColumn){40*span,32,2,1,8};
    RowLeaf *leaves=(RowLeaf *)(void *)(layout->columns+3);
    leaves[0]=(RowLeaf){I32,0,0,0};
    leaves[1]=(RowLeaf){STR,1,0,0};
    leaves[2]=(RowLeaf){UTF16,2,0,0};
    assert(native_header_row_repack(layout));
    assert(!layout->managed && !layout->inline_bytes);
    assert(layout->columns[0].width==4 && layout->columns[1].width==8 && layout->columns[2].width==8);
    assert(leaves[0].type==I32 && leaves[1].type==U64 && leaves[2].type==U64);
    assert(layout->pitch==(block ? (block==1 ? 24 : 20*block) : 20));
    unsigned length=1+nondet_unsigned()%16;
    size_t bytes=plain_row_payload(layout,length), capacity=plain_row_capacity(layout,bytes);
    assert(capacity>=length && bytes<=MAX_HEAP);
    unsigned a=nondet_unsigned()%length,b=nondet_unsigned()%length;
    unsigned x=nondet_unsigned()%3,y=nondet_unsigned()%3;
    size_t left=plain_row_column(layout,capacity,a,x),right=plain_row_column(layout,capacity,b,y);
    assert(layout->columns[x].width<=bytes && left<=bytes-layout->columns[x].width);
    assert(layout->columns[y].width<=bytes && right<=bytes-layout->columns[y].width);
    assert(!(left%layout->columns[x].alignment) && !(right%layout->columns[y].alignment));
    if (a!=b || x!=y) {
        if (left<right) assert(layout->columns[x].width<=right-left);
        else assert(layout->columns[y].width<=left-right);
    }
    return 0;
}
